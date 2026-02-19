#include "../include/execution.h"
#include "../include/serialization.h"
#include "../include/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <endian.h>
#include <time.h>

// Exécute une commande simple avec fork/exec
// IMPORTANT: Utilise toujours O_APPEND car le truncate est fait au début de start_task_async
static int execute_simple_cmd(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir) {
    if (!cmd || cmd->type != CMD_SIMPLE || !cmd->argv) {
        return -1;
    }
    
    pid_t pid = fork();
    
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    
    if (pid == 0) {
        // Processus fils
        // Note: Le répertoire de travail est déjà correct (run_dir) grâce à daemon(1, 0)
        (void)workdir; // Paramètre conservé pour compatibilité future
        
        // Ouvrir stdout - TOUJOURS en APPEND
        int stdout_fd = open(stdout_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (stdout_fd < 0) {
            perror("open stdout");
            exit(127);
        }
        
        // Ouvrir stderr - TOUJOURS en APPEND
        int stderr_fd = open(stderr_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (stderr_fd < 0) {
            perror("open stderr");
            close(stdout_fd);
            exit(127);
        }
        
        // Rediriger stdout et stderr
        if (dup2(stdout_fd, STDOUT_FILENO) < 0) {
            perror("dup2 stdout");
            exit(127);
        }
        
        if (dup2(stderr_fd, STDERR_FILENO) < 0) {
            perror("dup2 stderr");
            exit(127);
        }
        
        // Fermer les descripteurs originaux
        close(stdout_fd);
        close(stderr_fd);
        
        // Exécuter la commande
        execvp(cmd->argv[0], cmd->argv);
        
        // Si on arrive ici, execvp a échoué
        perror("execvp");
        exit(127);
    }
    
    // Processus père
    int status;
    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    
    // Récupérer le code de retour
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    
    // Si terminé par un signal
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    
    return -1;
}

// Exécute une séquence de commandes (récursif)
static int execute_sequence(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir);
static int execute_pipeline(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir);
static int execute_conditional(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir);

// Fonction auxiliaire pour exécuter n'importe quelle commande
// TOUJOURS en APPEND - le truncate est fait UNE SEULE FOIS au début
static int execute_any_cmd(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir) {
    if (!cmd) return -1;
    
    if (cmd->type == CMD_SIMPLE) {
        return execute_simple_cmd(cmd, stdout_path, stderr_path, workdir);
    }
    else if (cmd->type == CMD_SEQUENCE) {
        return execute_sequence(cmd, stdout_path, stderr_path, workdir);
    }
    else if (cmd->type == CMD_PIPELINE) {
        return execute_pipeline(cmd, stdout_path, stderr_path, workdir);
    }
    else if (cmd->type == CMD_CONDITIONAL) {
        return execute_conditional(cmd, stdout_path, stderr_path, workdir);
    }
    
    return -1;
}

static int execute_sequence(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir) {
    if (!cmd || cmd->type != CMD_SEQUENCE || !cmd->subcmds) {
        return -1;
    }
    
    int last_exitcode = 0;
    
    // Exécuter chaque sous-commande (toutes en append)
    for (int i = 0; i < cmd->nb_subcmds; i++) {
        last_exitcode = execute_any_cmd(cmd->subcmds[i], stdout_path, stderr_path, workdir);
    }
    
    return last_exitcode;
}

// Exécute un pipeline de commandes
static int execute_pipeline(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir) {
    if (!cmd || cmd->type != CMD_PIPELINE || !cmd->subcmds || cmd->nb_subcmds < 2) {
        return -1;
    }
    
    int nb_cmds = cmd->nb_subcmds;
    int pipes[nb_cmds - 1][2];
    pid_t pids[nb_cmds];
    
    // Créer tous les pipes
    for (int i = 0; i < nb_cmds - 1; i++) {
        if (pipe(pipes[i]) < 0) {
            perror("pipe");
            return -1;
        }
    }
    
    // Lancer chaque commande
    for (int i = 0; i < nb_cmds; i++) {
        pids[i] = fork();
        
        if (pids[i] < 0) {
            perror("fork");
            return -1;
        }
        
        if (pids[i] == 0) {
            // Processus fils
            // Note: Le répertoire de travail est déjà correct (run_dir) grâce à daemon(1, 0)
            (void)workdir; // Paramètre conservé pour compatibilité future
            
            // Rediriger stdin depuis le pipe précédent
            if (i > 0) {
                dup2(pipes[i-1][0], STDIN_FILENO);
            }
            
            // Rediriger stdout vers le pipe suivant
            if (i < nb_cmds - 1) {
                dup2(pipes[i][1], STDOUT_FILENO);
            } else {
                // Dernière commande : rediriger vers le fichier (APPEND)
                int stdout_fd = open(stdout_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
                if (stdout_fd >= 0) {
                    dup2(stdout_fd, STDOUT_FILENO);
                    close(stdout_fd);
                }
            }
            
            // Rediriger stderr (APPEND)
            int stderr_fd = open(stderr_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (stderr_fd >= 0) {
                dup2(stderr_fd, STDERR_FILENO);
                close(stderr_fd);
            }
            
            // Fermer tous les pipes
            for (int j = 0; j < nb_cmds - 1; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            
            // Exécuter la commande (simple uniquement pour l'instant)
            if (cmd->subcmds[i]->type == CMD_SIMPLE) {
                execvp(cmd->subcmds[i]->argv[0], cmd->subcmds[i]->argv);
                perror("execvp");
                exit(127);
            } else {
                fprintf(stderr, "Pipeline supports only simple commands\n");
                exit(127);
            }
        }
    }
    
    // Processus père : fermer tous les pipes
    for (int i = 0; i < nb_cmds - 1; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    
    // Attendre tous les processus et récupérer le code de retour du dernier
    int last_exitcode = 0;
    for (int i = 0; i < nb_cmds; i++) {
        int status;
        waitpid(pids[i], &status, 0);
        
        if (i == nb_cmds - 1) {
            if (WIFEXITED(status)) {
                last_exitcode = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                last_exitcode = 128 + WTERMSIG(status);
            } else {
                last_exitcode = 0xFFFF;
            }
        }
    }
    
    return last_exitcode;
}

// Exécute une commande conditionnelle
static int execute_conditional(cmd_t *cmd, const char *stdout_path, const char *stderr_path, const char *workdir) {
    if (!cmd || cmd->type != CMD_CONDITIONAL || !cmd->subcmds) {
        return -1;
    }
    
    if (cmd->nb_subcmds < 2 || cmd->nb_subcmds > 3) {
        return -1;
    }
    
    // Exécuter la condition (première sous-commande)
    int cond_exitcode = execute_any_cmd(cmd->subcmds[0], stdout_path, stderr_path, workdir);
    
    // Si la condition est vraie (exitcode == 0), exécuter then
    if (cond_exitcode == 0) {
        return execute_any_cmd(cmd->subcmds[1], stdout_path, stderr_path, workdir);
    }
    // Sinon, exécuter else s'il existe
    else if (cmd->nb_subcmds == 3) {
        return execute_any_cmd(cmd->subcmds[2], stdout_path, stderr_path, workdir);
    }
    
    return cond_exitcode;
}

int log_execution(const char *task_dir, time_t timestamp, int exitcode) {
    char log_path[PATH_MAX];
    snprintf(log_path, PATH_MAX, "%s/times-exitcodes", task_dir);
    
    // Ouvrir en mode append
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        perror("open times-exitcodes");
        return -1;
    }
    
    // Écrire TIME (int64, big-endian)
    int64_t time_val = (int64_t)timestamp;
    uint64_t time_be = htobe64((uint64_t)time_val);
    if (write(fd, &time_be, sizeof(int64_t)) != sizeof(int64_t)) {
        perror("write time");
        close(fd);
        return -1;
    }
    
    // Écrire EXITCODE (uint16, big-endian)
    uint16_t exitcode_val;
    if (exitcode >= 0 && exitcode <= 255) {
        exitcode_val = (uint16_t)exitcode;
    } else {
        exitcode_val = 0xFFFF;  // Cas anormal
    }
    uint16_t exitcode_be = htobe16(exitcode_val);
    if (write(fd, &exitcode_be, sizeof(uint16_t)) != sizeof(uint16_t)) {
        perror("write exitcode");
        close(fd);
        return -1;
    }
    
    close(fd);
    return 0;
}

// Lance une tâche en arrière-plan sans l'attendre
int start_task_async(task_t *task) {
    if (!task || !task->cmd) {
        return -1;
    }

    // Si une tâche est déjà en cours, ne pas en lancer une nouvelle
    if (task->running_pid != 0) {
        return -1;
    }

    // Utiliser le temps actuel arrondi à la seconde comme timestamp
    // Cela permet que le timestamp enregistré corresponde à ce que la commande date affiche
    time_t now = time(NULL);
    task->start_time = now;

    // Chemins des fichiers de sortie
    char stdout_path[PATH_MAX];
    char stderr_path[PATH_MAX];
    snprintf(stdout_path, PATH_MAX, "%s/stdout", task->task_dir);
    snprintf(stderr_path, PATH_MAX, "%s/stderr", task->task_dir);

    // Initialiser les fichiers (truncate) - UNE SEULE FOIS au début
    int stdout_fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int stderr_fd = open(stderr_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (stdout_fd >= 0) close(stdout_fd);
    if (stderr_fd >= 0) close(stderr_fd);

    // Fork pour exécuter la commande
    pid_t pid = fork();

    if (pid < 0) {
        perror("fork");
        return -1;
    }

    if (pid == 0) {
        // Processus enfant - exécuter la commande via execute_any_cmd
        int exitcode = execute_any_cmd(task->cmd, stdout_path, stderr_path, task->task_dir);

        // L'enfant se termine ici
        exit(exitcode >= 0 ? exitcode : 127);
    }

    // Processus parent - stocker le PID et continuer
    task->running_pid = pid;
    return 0;
}

// Vérifie les tâches en cours et collecte les résultats
int check_running_tasks(task_t **tasks, int nb_tasks) {
    int count = 0;

    for (int i = 0; i < nb_tasks; i++) {
        if (tasks[i]->running_pid == 0) {
            continue;  // Pas de processus en cours
        }

        // Vérifier si le processus est terminé (non-bloquant)
        int status;
        pid_t result = waitpid(tasks[i]->running_pid, &status, WNOHANG);

        if (result == tasks[i]->running_pid) {
            // Le processus est terminé
            int exitcode = -1;

            if (WIFEXITED(status)) {
                exitcode = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exitcode = 128 + WTERMSIG(status);
            }

            // Enregistrer dans le log
            log_execution(tasks[i]->task_dir, tasks[i]->start_time, exitcode);

            // Recalculer la prochaine exécution - IMPORTANT!
            tasks[i]->next_execution = calculate_next_execution(&tasks[i]->timing, tasks[i]->start_time + 60);

            // Réinitialiser l'état
            tasks[i]->running_pid = 0;
            tasks[i]->start_time = 0;

            count++;
        }
        else if (result == -1) {
            // Erreur (processus n'existe plus?)
            perror("waitpid");
            tasks[i]->running_pid = 0;
            tasks[i]->start_time = 0;
        }
        // Sinon result == 0, le processus est toujours en cours
    }

    return count;
}

// Version synchrone pour compatibilité avec le code existant
int execute_task(task_t *task) {
    if (!task || !task->cmd) {
        return -1;
    }

    time_t now = time(NULL);

    // Chemins des fichiers de sortie
    char stdout_path[PATH_MAX];
    char stderr_path[PATH_MAX];
    snprintf(stdout_path, PATH_MAX, "%s/stdout", task->task_dir);
    snprintf(stderr_path, PATH_MAX, "%s/stderr", task->task_dir);

    // Initialiser les fichiers (truncate) - UNE SEULE FOIS
    int stdout_fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int stderr_fd = open(stderr_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (stdout_fd >= 0) close(stdout_fd);
    if (stderr_fd >= 0) close(stderr_fd);

    int exitcode = execute_any_cmd(task->cmd, stdout_path, stderr_path, task->task_dir);

    // Enregistrer dans le log
    log_execution(task->task_dir, now, exitcode);

    // Recalculer la prochaine exécution
    task->next_execution = calculate_next_execution(&task->timing, now + 60);

    return exitcode;
}