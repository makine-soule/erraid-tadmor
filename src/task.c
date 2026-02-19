#include "../include/task.h"
#include "../include/serialization.h"
#include "../include/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <endian.h>

// Lecture récursive d'une commande
cmd_t* read_cmd(const char *cmd_dir) {
    cmd_t *cmd = malloc(sizeof(cmd_t));
    if (!cmd) {
        perror("malloc cmd");
        return NULL;
    }
    
    // Initialiser
    cmd->argv = NULL;
    cmd->argc = 0;
    cmd->subcmds = NULL;
    cmd->nb_subcmds = 0;
    
    // Lire le fichier type
    char type_path[PATH_MAX];
    snprintf(type_path, PATH_MAX, "%s/type", cmd_dir);
    
    int fd = open(type_path, O_RDONLY);
    if (fd < 0) {
        perror("open type file");
        free(cmd);
        return NULL;
    }
    
    if (read_uint16(fd, &cmd->type) < 0) {
        perror("read type");
        close(fd);
        free(cmd);
        return NULL;
    }
    close(fd);
    
    // Selon le type
    if (cmd->type == CMD_SIMPLE) {
        // Lire argv
        char argv_path[PATH_MAX];
        snprintf(argv_path, PATH_MAX, "%s/argv", cmd_dir);
        
        int argv_fd = open(argv_path, O_RDONLY);
        if (argv_fd < 0) {
            perror("open argv file");
            free(cmd);
            return NULL;
        }
        
        cmd->argv = read_arguments(argv_fd, &cmd->argc);
        close(argv_fd);
        
        if (!cmd->argv) {
            fprintf(stderr, "Failed to read arguments\n");
            free(cmd);
            return NULL;
        }
    }
    
    else if (cmd->type == CMD_SEQUENCE || cmd->type == CMD_PIPELINE || cmd->type == CMD_CONDITIONAL) {
        // Lire les sous-commandes (répertoires 0, 1, 2, ...)
        int capacity = 4;
        cmd->subcmds = malloc(capacity * sizeof(cmd_t*));
        if (!cmd->subcmds) {
            free(cmd);
            return NULL;
        }
        
        int i = 0;
        while (1) {
            char subdir[PATH_MAX];
            snprintf(subdir, PATH_MAX, "%s/%d", cmd_dir, i);
            
            // Vérifier si le répertoire existe
            struct stat st;
            if (stat(subdir, &st) != 0 || !S_ISDIR(st.st_mode)) {
                break;  // Plus de sous-répertoires
            }
            
            // Agrandir le tableau si nécessaire
            if (i >= capacity) {
                capacity *= 2;
                cmd_t **new_subcmds = realloc(cmd->subcmds, capacity * sizeof(cmd_t*));
                if (!new_subcmds) {
                    // Libérer ce qui a déjà été alloué
                    for (int j = 0; j < i; j++) {
                        free_cmd(cmd->subcmds[j]);
                    }
                    free(cmd->subcmds);
                    free(cmd);
                    return NULL;
                }
                cmd->subcmds = new_subcmds;
            }
            
            // Appel récursif
            cmd->subcmds[i] = read_cmd(subdir);
            if (!cmd->subcmds[i]) {
                // Erreur : libérer ce qui a déjà été chargé
                for (int j = 0; j < i; j++) {
                    free_cmd(cmd->subcmds[j]);
                }
                free(cmd->subcmds);
                free(cmd);
                return NULL;
            }
            
            i++;
        }
        
        cmd->nb_subcmds = i;

        // Vérifier la cohérence pour les conditionnelles
        if (cmd->type == CMD_CONDITIONAL && (cmd->nb_subcmds < 2 || cmd->nb_subcmds > 3)) {
            fprintf(stderr, "Invalid conditional: must have 2 or 3 subcmds\n");
            for (int j = 0; j < i; j++) {
                free_cmd(cmd->subcmds[j]);
            }
            free(cmd->subcmds);
            free(cmd);
            return NULL;
        }
    }
    else {
        fprintf(stderr, "Unknown command type: 0x%04X\n", cmd->type);
        free(cmd);
        return NULL;
    }
    
    return cmd;
}

// Lecture d'une tâche complète
task_t* read_task(const char *tasks_dir, uint64_t taskid) {
    task_t *task = malloc(sizeof(task_t));
    if (!task) {
        perror("malloc task");
        return NULL;
    }
    
    task->taskid = taskid;
    task->cmd = NULL;
    task->next_execution = -1;
    task->running_pid = 0;
    task->start_time = 0;

    // Construire le chemin du répertoire de la tâche
    snprintf(task->task_dir, PATH_MAX, "%s/%lu", tasks_dir, taskid);
    
    // Lire la commande
    char cmd_dir[PATH_MAX];
    snprintf(cmd_dir, PATH_MAX, "%s/cmd", task->task_dir);
    
    task->cmd = read_cmd(cmd_dir);
    if (!task->cmd) {
        fprintf(stderr, "Failed to read command for task %lu\n", taskid);
        free(task);
        return NULL;
    }
    
    // Lire le timing
    char timing_path[PATH_MAX];
    snprintf(timing_path, PATH_MAX, "%s/timing", task->task_dir);
    
    if (read_timing_from_file(timing_path, &task->timing) < 0) {
        fprintf(stderr, "Failed to read timing for task %lu\n", taskid);
        free_cmd(task->cmd);
        free(task);
        return NULL;
    }
    
    // Calculer la prochaine exécution
    task->next_execution = calculate_next_execution(&task->timing, time(NULL));

    return task;
}


// Chargement de toutes les tâches
task_t** load_all_tasks(const char *tasks_dir, int *nb_tasks_out) {
    DIR *dir = opendir(tasks_dir);
    if (!dir) {
        perror("opendir tasks");
        *nb_tasks_out = 0;
        return NULL;
    }
    
    task_t **tasks = NULL;
    int nb_tasks = 0;
    int capacity = 16;
    
    tasks = malloc(capacity * sizeof(task_t*));
    if (!tasks) {
        closedir(dir);
        *nb_tasks_out = 0;
        return NULL;
    }
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        // Ignorer . et ..
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        // Construire le chemin complet
        char full_path[PATH_MAX];
        snprintf(full_path, PATH_MAX, "%s/%s", tasks_dir, entry->d_name);
        
        // Vérifier que c'est un répertoire
        struct stat st;
        if (stat(full_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        
        // Vérifier que le nom est un nombre (taskid)
        char *endptr;
        uint64_t taskid = strtoull(entry->d_name, &endptr, 10);
        if (*endptr != '\0') {
            // Pas un nombre valide
            continue;
        }
        
        // Agrandir le tableau si nécessaire
        if (nb_tasks >= capacity) {
            capacity *= 2;
            task_t **new_tasks = realloc(tasks, capacity * sizeof(task_t*));
            if (!new_tasks) {
                // Libérer ce qui a été alloué
                for (int i = 0; i < nb_tasks; i++) {
                    free_task(tasks[i]);
                }
                free(tasks);
                closedir(dir);
                *nb_tasks_out = 0;
                return NULL;
            }
            tasks = new_tasks;
        }
        
        // Charger la tâche
        tasks[nb_tasks] = read_task(tasks_dir, taskid);
        if (tasks[nb_tasks]) {
            nb_tasks++;
        } else {
            fprintf(stderr, "Warning: skipping invalid task %lu\n", taskid);
        }
    }
    
    closedir(dir);
    *nb_tasks_out = nb_tasks;
    return tasks;
}

// Libération d'une commande (récursif)
void free_cmd(cmd_t *cmd) {
    if (!cmd) return;
    
    if (cmd->type == CMD_SIMPLE && cmd->argv) {
        for (int i = 0; i < cmd->argc; i++) {
            free(cmd->argv[i]);
        }
        free(cmd->argv);
    }
    else if ((cmd->type == CMD_SEQUENCE || cmd->type == CMD_PIPELINE || cmd->type == CMD_CONDITIONAL) && cmd->subcmds) {
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            free_cmd(cmd->subcmds[i]);
        }
        free(cmd->subcmds);
    }
    
    free(cmd);
}

// Libération d'une tâche
void free_task(task_t *task) {
    if (!task) return;
    
    if (task->cmd) {
        free_cmd(task->cmd);
    }
    
    free(task);
}

// Libération du tableau de tâches
void free_tasks(task_t **tasks, int nb_tasks) {
    if (!tasks) return;
    
    for (int i = 0; i < nb_tasks; i++) {
        free_task(tasks[i]);
    }
    
    free(tasks);
}

// Affichage d'une commande (pour debug)
void print_cmd(const cmd_t *cmd, int indent) {
    if (!cmd) return;
    
    for (int i = 0; i < indent; i++) printf("  ");
    
    if (cmd->type == CMD_SIMPLE) {
        for (int i = 0; i < cmd->argc; i++) {
            printf("%s ", cmd->argv[i]);
        }
        printf("\n");
    }
    else if (cmd->type == CMD_SEQUENCE) {
        printf("(\n");
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            print_cmd(cmd->subcmds[i], indent + 1);
            if (i < cmd->nb_subcmds - 1) {
                for (int j = 0; j < indent + 1; j++) printf("  ");
                printf(";\n");
            }
        }
        for (int i = 0; i < indent; i++) printf("  ");
        printf(")\n");
    }
    else if (cmd->type == CMD_PIPELINE) {
        printf("(\n");
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            print_cmd(cmd->subcmds[i], indent + 1);
            if (i < cmd->nb_subcmds - 1) {
                for (int j = 0; j < indent + 1; j++) printf("  ");
                printf("|\n");
            }
        }
        for (int i = 0; i < indent; i++) printf("  ");
        printf(")\n");
    }
    else if (cmd->type == CMD_CONDITIONAL) {
        printf("if\n");
        print_cmd(cmd->subcmds[0], indent + 1);
        for (int j = 0; j < indent; j++) printf("  ");
        printf("then\n");
        print_cmd(cmd->subcmds[1], indent + 1);
        if (cmd->nb_subcmds == 3) {
            for (int j = 0; j < indent; j++) printf("  ");
            printf("else\n");
            print_cmd(cmd->subcmds[2], indent + 1);
        }
        for (int j = 0; j < indent; j++) printf("  ");
        printf("fi\n");
    }
}

// Affichage d'une tâche (pour debug)
void print_task(const task_t *task) {
    if (!task) return;
    
    printf("%lu: ", task->taskid);
    print_timing(&task->timing);
    printf(" ");
    print_cmd(task->cmd, 0);
}



// Fonction utilitaire pour supprimer récursivement un répertoire
static int remove_directory_recursive(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        return -1;
    }
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        char full_path[PATH_MAX];
        snprintf(full_path, PATH_MAX, "%s/%s", path, entry->d_name);
        
        struct stat st;
        if (stat(full_path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                remove_directory_recursive(full_path);
            } else {
                unlink(full_path);
            }
        }
    }
    
    closedir(dir);
    return rmdir(path);
}

// Écriture récursive d'une commande sur disque
int write_cmd_to_disk(const char *cmd_dir, const cmd_t *cmd) {
    if (!cmd) return -1;
    
    // Créer le répertoire
    if (mkdir(cmd_dir, 0755) < 0 && errno != EEXIST) {
        perror("mkdir cmd_dir");
        return -1;
    }
    
    // Écrire le fichier type
    char type_path[PATH_MAX];
    snprintf(type_path, PATH_MAX, "%s/type", cmd_dir);
    
    int fd = open(type_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror("open type file for writing");
        return -1;
    }
    
    if (write_uint16(fd, cmd->type) < 0) {
        close(fd);
        return -1;
    }
    close(fd);
    
    // Selon le type
    if (cmd->type == CMD_SIMPLE) {
        // Écrire argv
        char argv_path[PATH_MAX];
        snprintf(argv_path, PATH_MAX, "%s/argv", cmd_dir);
        
        int argv_fd = open(argv_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (argv_fd < 0) {
            perror("open argv file for writing");
            return -1;
        }
        
        // Écrire ARGC
        if (write_uint32(argv_fd, (uint32_t)cmd->argc) < 0) {
            close(argv_fd);
            return -1;
        }
        
        // Écrire chaque argument
        for (int i = 0; i < cmd->argc; i++) {
            if (write_string(argv_fd, cmd->argv[i]) < 0) {
                close(argv_fd);
                return -1;
            }
        }
        
        close(argv_fd);
    }
    else if (cmd->type == CMD_SEQUENCE || cmd->type == CMD_PIPELINE || cmd->type == CMD_CONDITIONAL) {
        // Écrire chaque sous-commande dans un sous-répertoire
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            char subdir[PATH_MAX];
            snprintf(subdir, PATH_MAX, "%s/%d", cmd_dir, i);
            
            if (write_cmd_to_disk(subdir, cmd->subcmds[i]) < 0) {
                return -1;
            }
        }
    }
    
    return 0;
}

// Écriture d'une tâche complète sur disque
int write_task_to_disk(const char *tasks_dir, const task_t *task) {
    if (!task) return -1;
    
    // Créer le répertoire de la tâche
    char task_dir[PATH_MAX];
    snprintf(task_dir, PATH_MAX, "%s/%lu", tasks_dir, task->taskid);
    
    if (mkdir(task_dir, 0755) < 0 && errno != EEXIST) {
        perror("mkdir task_dir");
        return -1;
    }
    
    // Écrire le timing
    char timing_path[PATH_MAX];
    snprintf(timing_path, PATH_MAX, "%s/timing", task_dir);
    
    if (write_timing_to_file(timing_path, &task->timing) < 0) {
        return -1;
    }
    
    // Écrire la commande
    char cmd_dir[PATH_MAX];
    snprintf(cmd_dir, PATH_MAX, "%s/cmd", task_dir);
    
    if (write_cmd_to_disk(cmd_dir, task->cmd) < 0) {
        return -1;
    }
    
    return 0;
}

// Création d'une nouvelle tâche
task_t* create_task(uint64_t taskid, const timing_t *timing, cmd_t *cmd) {
    task_t *task = malloc(sizeof(task_t));
    if (!task) {
        return NULL;
    }
    
    task->taskid = taskid;
    task->cmd = cmd;
    task->timing = *timing;
    task->next_execution = calculate_next_execution(timing, time(NULL));
    task->task_dir[0] = '\0';  // Sera défini lors de l'écriture
    task->running_pid = 0;
    task->start_time = 0;

    return task;
}

// Suppression d'une tâche du disque
int remove_task_from_disk(const char *tasks_dir, uint64_t taskid) {
    char task_dir[PATH_MAX];
    snprintf(task_dir, PATH_MAX, "%s/%lu", tasks_dir, taskid);
    
    return remove_directory_recursive(task_dir);
}

// Trouver le prochain taskid disponible
uint64_t get_next_taskid(const char *tasks_dir) {
    DIR *dir = opendir(tasks_dir);
    if (!dir) {
        return 1;  // Premier taskid si le répertoire n'existe pas
    }
    
    uint64_t max_taskid = 0;
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        char *endptr;
        uint64_t taskid = strtoull(entry->d_name, &endptr, 10);
        if (*endptr == '\0' && taskid > max_taskid) {
            max_taskid = taskid;
        }
    }
    
    closedir(dir);
    return max_taskid + 1;
}
