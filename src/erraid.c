#include "../include/common.h"
#include "../include/task.h"
#include "../include/execution.h"
#include "../include/communication.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pwd.h>
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <endian.h>


// Variable globale pour l'arrêt propre
volatile sig_atomic_t should_stop = 0;

// Gestionnaire de signal
void signal_handler(int signum) {
    (void)signum;
    should_stop = 1;
}

// Trouve la prochaine tâche à exécuter
static task_t* find_next_task(task_t **tasks, int nb_tasks) {
    task_t *next = NULL;
    time_t earliest = -1;
    
    for (int i = 0; i < nb_tasks; i++) {
        if (tasks[i]->next_execution == -1) {
            continue;
        }
        
        if (earliest == -1 || tasks[i]->next_execution < earliest) {
            earliest = tasks[i]->next_execution;
            next = tasks[i];
        }
    }
    
    return next;
}

// Traiter une requête LIST
static int handle_list(int reply_fd, task_t **tasks, int nb_tasks) {
    return write_reply_ok_list(reply_fd, tasks, nb_tasks);
}

// Traiter une requête TIMES_EXITCODES
static int handle_times_exitcodes(int reply_fd, task_t **tasks, int nb_tasks, uint64_t taskid) {
    // Trouver la tâche
    task_t *task = NULL;
    for (int i = 0; i < nb_tasks; i++) {
        if (tasks[i]->taskid == taskid) {
            task = tasks[i];
            break;
        }
    }
    
    if (!task) {
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Lire le fichier times-exitcodes
    char log_path[PATH_MAX];
    snprintf(log_path, PATH_MAX, "%s/times-exitcodes", task->task_dir);
    
    int log_fd = open(log_path, O_RDONLY);
    if (log_fd < 0) {
        // Fichier n'existe pas ou erreur = pas encore d'exécutions
        execution_t *empty = NULL;
        return write_reply_ok_times_exitcodes(reply_fd, empty, 0);
    }
    
    // Compter le nombre d'entrées
    struct stat st;
    if (fstat(log_fd, &st) < 0) {
        close(log_fd);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    int entry_size = sizeof(int64_t) + sizeof(uint16_t); // 10 octets
    int nb_execs = st.st_size / entry_size;
    
    if (nb_execs == 0) {
        close(log_fd);
        execution_t *empty = NULL;
        return write_reply_ok_times_exitcodes(reply_fd, empty, 0);
    }
    
    // Lire toutes les entrées
    execution_t *execs = malloc(nb_execs * sizeof(execution_t));
    if (!execs) {
        close(log_fd);
        return -1;
    }
    
    for (int i = 0; i < nb_execs; i++) {
        uint64_t time_be;
        if (read(log_fd, &time_be, sizeof(int64_t)) != sizeof(int64_t)) {
            free(execs);
            close(log_fd);
            return -1;
        }
        execs[i].timestamp = (int64_t)be64toh(time_be);
        
        uint16_t exitcode_be;
        if (read(log_fd, &exitcode_be, sizeof(uint16_t)) != sizeof(uint16_t)) {
            free(execs);
            close(log_fd);
            return -1;
        }
        execs[i].exitcode = be16toh(exitcode_be);
    }
    
    close(log_fd);
    
    int ret = write_reply_ok_times_exitcodes(reply_fd, execs, nb_execs);
    free(execs);
    return ret;
}

// Traiter une requête STDOUT ou STDERR
static int handle_output(int reply_fd, task_t **tasks, int nb_tasks, uint64_t taskid, bool is_stdout) {
    // Trouver la tâche
    task_t *task = NULL;
    for (int i = 0; i < nb_tasks; i++) {
        if (tasks[i]->taskid == taskid) {
            task = tasks[i];
            break;
        }
    }
    
    if (!task) {
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Vérifier qu'il y a eu au moins une exécution
    char log_path[PATH_MAX];
    snprintf(log_path, PATH_MAX, "%s/times-exitcodes", task->task_dir);
    
    struct stat st;
    if (stat(log_path, &st) < 0 || st.st_size == 0) {
        return write_reply_error(reply_fd, ERRCODE_NOT_RUN);
    }
    
    // Lire le fichier stdout ou stderr
    char output_path[PATH_MAX];
    snprintf(output_path, PATH_MAX, "%s/%s", task->task_dir, is_stdout ? "stdout" : "stderr");
    
    int output_fd = open(output_path, O_RDONLY);
    if (output_fd < 0) {
        // Fichier n'existe pas = sortie vide
        return write_reply_ok_output(reply_fd, "", 0);
    }
    
    if (fstat(output_fd, &st) < 0) {
        close(output_fd);
        return write_reply_ok_output(reply_fd, "", 0);
    }
    
    size_t file_size = st.st_size;
    
    char *content = malloc(file_size);
    if (!content) {
        close(output_fd);
        return -1;
    }
    
    size_t total_read = 0;
    while (total_read < file_size) {
        ssize_t n = read(output_fd, content + total_read, file_size - total_read);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(content);
            close(output_fd);
            return -1;
        }
        if (n == 0) break;
        total_read += n;
    }
    close(output_fd);
    
    int ret = write_reply_ok_output(reply_fd, content, total_read);
    free(content);
    return ret;
}


// Traiter une requête CREATE
static int handle_create(int reply_fd, const char *tasks_dir, task_t ***tasks, int *nb_tasks, request_create_data_t *req) {
    // Générer le nouveau taskid
    uint64_t taskid = get_next_taskid(tasks_dir);
    
    // Créer la commande simple
    cmd_t *cmd = malloc(sizeof(cmd_t));
    if (!cmd) {
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    cmd->type = CMD_SIMPLE;
    cmd->argc = req->argc;
    cmd->argv = req->argv;
    cmd->subcmds = NULL;
    cmd->nb_subcmds = 0;
    
    // Ne pas libérer req->argv car on l'a transféré à cmd
    req->argv = NULL;
    
    // Créer la tâche
    task_t *task = create_task(taskid, &req->timing, cmd);
    if (!task) {
        free_cmd(cmd);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    snprintf(task->task_dir, PATH_MAX, "%s/%lu", tasks_dir, taskid);
    
    // Écrire sur disque
    if (write_task_to_disk(tasks_dir, task) < 0) {
        free_task(task);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Ajouter à la liste en mémoire
    *tasks = realloc(*tasks, (*nb_tasks + 1) * sizeof(task_t*));
    if (!*tasks) {
        free_task(task);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    (*tasks)[*nb_tasks] = task;
    (*nb_tasks)++;
    
    return write_reply_ok_taskid(reply_fd, taskid);
}

// Traiter une requête COMBINE
static int handle_combine(int reply_fd, const char *tasks_dir, task_t ***tasks, int *nb_tasks, request_combine_data_t *req) {
    // Vérifier que toutes les tâches existent et les collecter
    cmd_t **subcmds = malloc(req->nb_tasks * sizeof(cmd_t*));
    task_t **source_tasks = malloc(req->nb_tasks * sizeof(task_t*));
    if (!subcmds || !source_tasks) {
        free(subcmds);
        free(source_tasks);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    for (int i = 0; i < req->nb_tasks; i++) {
        bool found = false;
        for (int j = 0; j < *nb_tasks; j++) {
            if ((*tasks)[j]->taskid == req->taskids[i]) {
                source_tasks[i] = (*tasks)[j];
                subcmds[i] = (*tasks)[j]->cmd;
                (*tasks)[j]->cmd = NULL;
                found = true;
                break;
            }
        }
        
        if (!found) {
            // Libérer ce qu'on a déjà alloué
            for (int k = 0; k < i; k++) {
                free_cmd(subcmds[k]);
            }
            free(subcmds);
            free(source_tasks);
            return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
        }
    }
    
    // Créer la commande combinée
    cmd_t *combined_cmd = malloc(sizeof(cmd_t));
    if (!combined_cmd) {
        for (int i = 0; i < req->nb_tasks; i++) {
            free_cmd(subcmds[i]);
        }
        free(subcmds);
        free(source_tasks);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    combined_cmd->type = req->type;
    combined_cmd->argv = NULL;
    combined_cmd->argc = 0;
    combined_cmd->subcmds = subcmds;
    combined_cmd->nb_subcmds = req->nb_tasks;
    
    // Générer le nouveau taskid
    uint64_t taskid = get_next_taskid(tasks_dir);
    
    // Créer la tâche
    task_t *task = create_task(taskid, &req->timing, combined_cmd);
    if (!task) {
        free_cmd(combined_cmd);
        free(source_tasks);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    snprintf(task->task_dir, PATH_MAX, "%s/%lu", tasks_dir, taskid);
    
    // Écrire sur disque
    if (write_task_to_disk(tasks_dir, task) < 0) {
        free_task(task);
        free(source_tasks);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Supprimer les tâches sources
    for (int i = 0; i < req->nb_tasks; i++) {
        uint64_t source_taskid = source_tasks[i]->taskid;
        
        // Supprimer du disque
        remove_task_from_disk(tasks_dir, source_taskid);
        
        // Supprimer de la mémoire
        for (int j = 0; j < *nb_tasks; j++) {
            if ((*tasks)[j]->taskid == source_taskid) {
                free_task((*tasks)[j]);
                
                // Décaler les éléments
                for (int k = j; k < *nb_tasks - 1; k++) {
                    (*tasks)[k] = (*tasks)[k + 1];
                }
                (*nb_tasks)--;
                break;
            }
        }
    }
    
    free(source_tasks);
    
    // Ajouter la nouvelle tâche
    *tasks = realloc(*tasks, (*nb_tasks + 1) * sizeof(task_t*));
    if (!*tasks) {
        free_task(task);
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    (*tasks)[*nb_tasks] = task;
    (*nb_tasks)++;
    
    return write_reply_ok_taskid(reply_fd, taskid);
}

// Traiter une requête REMOVE
static int handle_remove(int reply_fd, const char *tasks_dir, task_t ***tasks, int *nb_tasks,
                        uint64_t taskid) {
    // Trouver la tâche
    int index = -1;
    for (int i = 0; i < *nb_tasks; i++) {
        if ((*tasks)[i]->taskid == taskid) {
            index = i;
            break;
        }
    }
    
    if (index == -1) {
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Supprimer du disque
    if (remove_task_from_disk(tasks_dir, taskid) < 0) {
        return write_reply_error(reply_fd, ERRCODE_NOT_FOUND);
    }
    
    // Libérer la mémoire
    free_task((*tasks)[index]);
    
    // Décaler les éléments
    for (int i = index; i < *nb_tasks - 1; i++) {
        (*tasks)[i] = (*tasks)[i + 1];
    }
    (*nb_tasks)--;
    
    // Réduire le tableau (optionnel)
    if (*nb_tasks > 0) {
        *tasks = realloc(*tasks, *nb_tasks * sizeof(task_t*));
    } else {
        free(*tasks);
        *tasks = NULL;
    }
    
    return write_reply_ok_empty(reply_fd);
}

// Traiter une requête
static int handle_request(int request_fd, int reply_fd, const char *tasks_dir,task_t ***tasks, int *nb_tasks){
    uint16_t opcode;
    void *data = NULL;
    
    if (read_request(request_fd, &opcode, &data) < 0) {
        return -1;
    }
    
    int ret = 0;
    
    switch (opcode) {
        case OPCODE_LIST:
            ret = handle_list(reply_fd, *tasks, *nb_tasks);
            break;

        case OPCODE_CREATE: {
            request_create_data_t *req = (request_create_data_t*)data;
            ret = handle_create(reply_fd, tasks_dir, tasks, nb_tasks, req);
            break;
        }
        
        case OPCODE_COMBINE: {
            request_combine_data_t *req = (request_combine_data_t*)data;
            ret = handle_combine(reply_fd, tasks_dir, tasks, nb_tasks, req);
            break;
        }
        
        case OPCODE_REMOVE: {
            uint64_t taskid = *(uint64_t*)data;
            ret = handle_remove(reply_fd, tasks_dir, tasks, nb_tasks, taskid);
            break;
        }
            
        case OPCODE_TIMES_EXITCODES: {
            uint64_t taskid = *(uint64_t*)data;
            ret = handle_times_exitcodes(reply_fd, *tasks, *nb_tasks, taskid);
            break;
        }
        
        case OPCODE_STDOUT: {
            uint64_t taskid = *(uint64_t*)data;
            ret = handle_output(reply_fd, *tasks, *nb_tasks, taskid, true);
            break;
        }
        
        case OPCODE_STDERR: {
            uint64_t taskid = *(uint64_t*)data;
            ret = handle_output(reply_fd, *tasks, *nb_tasks, taskid, false);
            break;
        }
        
        case OPCODE_TERMINATE:
            ret = write_reply_ok_empty(reply_fd);
            should_stop = 1;
            break;
            
        default:
            fprintf(stderr, "Unhandled opcode: 0x%04X\n", opcode);
            ret = -1;
            break;
    }
    
    free_request_data(opcode, data);
    return ret;
}

// Affiche l'usage
void print_usage(const char *prog_name) {
    fprintf(stderr, "Usage: %s [-F] [-R RUN_DIRECTORY] [-P PIPES_DIR]\n", prog_name);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -F                Exécution en avant-plan (sans démonisation)\n");
    fprintf(stderr, "  -R RUN_DIRECTORY  Répertoire de stockage\n");
    fprintf(stderr, "  -P PIPES_DIR      Répertoire des tubes\n");
}

int main(int argc, char *argv[]) {
    // Répertoire de stockage
    char run_dir[PATH_MAX];
    char pipes_dir[PATH_MAX];
    bool run_dir_specified = false;
    bool pipes_dir_specified = false;
    bool foreground = false;
    
    // Valeur par défaut
    char *user = getenv("USER");
    if (!user) {
        struct passwd *pw = getpwuid(getuid());
        if (pw) {
            user = pw->pw_name;
        } else {
            user = "unknown";
        }
    }
    snprintf(run_dir, PATH_MAX, DEFAULT_RUN_DIR, user);
    
    // Parser les options
    int opt;
    while ((opt = getopt(argc, argv, "FR:P:h")) != -1) {
        switch (opt) {
            case 'F':
                foreground = true;
                break;
            case 'R':
                snprintf(run_dir, PATH_MAX, "%s", optarg);
                run_dir_specified = true;
                break;
            case 'P':
                snprintf(pipes_dir, PATH_MAX, "%s", optarg);
                pipes_dir_specified = true;
                break;
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                return 1;
        }
    }

        
    // Si pipes_dir non spécifié, utiliser run_dir/pipes
    if (!pipes_dir_specified) {
        snprintf(pipes_dir, PATH_MAX, "%s/pipes", run_dir);
    }
    
    // Créer le répertoire de stockage s'il n'existe pas
    if (mkdir(run_dir, 0755) < 0 && errno != EEXIST) {
        perror("mkdir run_dir");
        return 1;
    }
    
    // Créer les pipes IMMÉDIATEMENT - AVANT TOUT LE RESTE
    if (create_pipes(pipes_dir) < 0) {
        fprintf(stderr, "Error creating pipes\n");
        return 1;
    }
    
    // Ignorer SIGPIPE (après création des pipes)
    struct sigaction sa_ignore;
    sa_ignore.sa_handler = SIG_IGN;
    sigemptyset(&sa_ignore.sa_mask);
    sa_ignore.sa_flags = 0;
    sigaction(SIGPIPE, &sa_ignore, NULL);
    
    // Construire le chemin du répertoire tasks
    char tasks_dir[PATH_MAX];
    snprintf(tasks_dir, PATH_MAX, "%s/%s", run_dir, TASKS_SUBDIR);
    
    // Vérifier que le répertoire tasks existe
    struct stat st;
    if (stat(tasks_dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
        if (!run_dir_specified) {
            char cwd[PATH_MAX];
            if (getcwd(cwd, sizeof(cwd)) != NULL) {
                snprintf(tasks_dir, PATH_MAX, "%s/%s", cwd, TASKS_SUBDIR);
                if (stat(tasks_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
                    snprintf(run_dir, PATH_MAX, "%s", cwd);
                } else {
                    // Créer le répertoire tasks s'il n'existe pas
                    snprintf(tasks_dir, PATH_MAX, "%s/%s", run_dir, TASKS_SUBDIR);
                    if (mkdir(tasks_dir, 0755) < 0 && errno != EEXIST) {
                        fprintf(stderr, "Error: tasks directory not found\n");
                        return 1;
                    }
                }
            } else {
                fprintf(stderr, "Error: cannot get current directory\n");
                return 1;
            }
        } else {
            // run_dir spécifié mais tasks n'existe pas - le créer
            if (mkdir(tasks_dir, 0755) < 0 && errno != EEXIST) {
                fprintf(stderr, "Error: tasks directory not found: %s\n", tasks_dir);
                return 1;
            }
        }
    }

    // Démonisation si nécessaire
    if (!foreground) {
        // daemon(1, 0) : garder le répertoire courant, rediriger stdin/stdout/stderr vers /dev/null
        if (daemon(1, 0) < 0) {
            perror("daemon");
            return 1;
        }
    }
    
    // Installer le gestionnaire de signal
    struct sigaction sa;
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // Ne pas utiliser SA_RESTART pour que poll() soit interrompu
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    
    // Charger toutes les tâches
    int nb_tasks = 0;
    task_t **tasks = load_all_tasks(tasks_dir, &nb_tasks);
    
    if (!tasks && nb_tasks != 0) {
        fprintf(stderr, "Error loading tasks\n");
        return 1;
    }
    
    // Si tasks est NULL mais nb_tasks == 0, allouer un tableau vide
    if (!tasks) {
        tasks = malloc(sizeof(task_t*));
        if (!tasks) {
            fprintf(stderr, "Error allocating tasks array\n");
            return 1;
        }
    }
    
    // Afficher les tâches (seulement en mode foreground)
    if (foreground) {
        for (int i = 0; i < nb_tasks; i++) {
            print_task(tasks[i]);
        }
    }



    // Ouvrir les tubes (en mode non-bloquant pour request)
    int request_fd = open_request_pipe_read(pipes_dir);
    if (request_fd < 0) {
        perror("open request pipe");
        free_tasks(tasks, nb_tasks);
        return 1;
    }

    // Mettre en mode non-bloquant
    int flags = fcntl(request_fd, F_GETFL);
    fcntl(request_fd, F_SETFL, flags | O_NONBLOCK);

    // Boucle principale - continuer même si nb_tasks == 0 pour gérer les requêtes CREATE
    while (!should_stop) {
        // Vérifier les tâches en cours et collecter les résultats
        check_running_tasks(tasks, nb_tasks);

        // Lancer toutes les tâches qui doivent s'exécuter maintenant (en parallèle)
        // IMPORTANT: Faire ceci AVANT d'attendre les requêtes pour ne pas manquer d'exécutions
        time_t now = time(NULL);
        for (int i = 0; i < nb_tasks; i++) {
            if (tasks[i]->next_execution != -1 && now >= tasks[i]->next_execution && tasks[i]->running_pid == 0) {
                start_task_async(tasks[i]);
            }
        }

        task_t *next_task = find_next_task(tasks, nb_tasks);

        time_t wait_time = 0;

        if (next_task) {
            wait_time = next_task->next_execution - now;
            if (wait_time < 0) wait_time = 0;
            // Limiter l'attente à 1 seconde pour vérifier régulièrement les tâches
            if (wait_time > 1) wait_time = 1;
        } else {
            wait_time = 1; // Vérifier toutes les secondes s'il y a des processus en cours
        }

        // Utiliser poll pour attendre soit un timeout soit une requête
        struct pollfd pfd;
        pfd.fd = request_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int timeout_ms = wait_time * 1000;

        int ret = poll(&pfd, 1, timeout_ms);

        if (ret < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        // Vérifier s'il y a une requête
        if (ret > 0 && (pfd.revents & POLLIN)) {
            // Ouvrir le tube de réponse
            int reply_fd = open_reply_pipe_write(pipes_dir);
            if (reply_fd >= 0) {
                handle_request(request_fd, reply_fd, tasks_dir, &tasks, &nb_tasks);

                close(reply_fd);
            } else {
                // Si on ne peut pas ouvrir le reply pipe, il faut quand même
                // consommer la requête pour ne pas laisser le request pipe
                // dans un état incohérent
                uint16_t opcode;
                void *data = NULL;
                if (read_request(request_fd, &opcode, &data) >= 0) {
                    free_request_data(opcode, data);
                }
                perror("open reply pipe");
            }
        }
    }

    // Attendre que toutes les tâches en cours se terminent avant de quitter
    for (int i = 0; i < nb_tasks; i++) {
        if (tasks[i]->running_pid != 0) {
            int status;
            waitpid(tasks[i]->running_pid, &status, 0);

            int exitcode = -1;
            if (WIFEXITED(status)) {
                exitcode = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exitcode = 128 + WTERMSIG(status);
            }

            log_execution(tasks[i]->task_dir, tasks[i]->start_time, exitcode);
            tasks[i]->running_pid = 0;
        }
    }
    
    close(request_fd);
    free_tasks(tasks, nb_tasks);
    
    return 0;
}
