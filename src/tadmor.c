#include "../include/common.h"
#include "../include/communication.h"
#include "../include/timing.h"
#include "../include/serialization.h"
#include "../include/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <time.h>
#include <endian.h>
#include <errno.h>

// Structure pour les données de réponse LIST
typedef struct {
    int nb_tasks;
    struct {
        uint64_t taskid;
        timing_t timing;
        char *commandline;
    } *tasks;
} reply_list_data_t;

// Structure pour les données de réponse TIMES_EXITCODES
typedef struct {
    int nb_execs;
    execution_t *execs;
} reply_times_data_t;

// Lecture récursive d'une commande depuis le protocole
static cmd_t* read_cmd_from_protocol(int fd) {
    cmd_t *cmd = malloc(sizeof(cmd_t));
    if (!cmd) return NULL;
    
    cmd->argv = NULL;
    cmd->argc = 0;
    cmd->subcmds = NULL;
    cmd->nb_subcmds = 0;
    
    // Lire TYPE
    if (read_uint16(fd, &cmd->type) < 0) {
        free(cmd);
        return NULL;
    }
    
    if (cmd->type == CMD_SIMPLE) {
        // Lire ARGC + ARGV
        cmd->argv = read_arguments(fd, &cmd->argc);
        if (!cmd->argv) {
            free(cmd);
            return NULL;
        }
    }
    else if (cmd->type == CMD_SEQUENCE || cmd->type == CMD_PIPELINE || cmd->type == CMD_CONDITIONAL) {
        // Lire NBCMDS
        uint32_t nb_subcmds;
        if (read_uint32(fd, &nb_subcmds) < 0) {
            free(cmd);
            return NULL;
        }
        
        cmd->nb_subcmds = (int)nb_subcmds;
        cmd->subcmds = malloc(nb_subcmds * sizeof(cmd_t*));
        if (!cmd->subcmds) {
            free(cmd);
            return NULL;
        }
        
        // Lire chaque sous-commande récursivement
        for (uint32_t i = 0; i < nb_subcmds; i++) {
            cmd->subcmds[i] = read_cmd_from_protocol(fd);
            if (!cmd->subcmds[i]) {
                // Libérer ce qui a déjà été alloué
                for (uint32_t j = 0; j < i; j++) {
                    free_cmd(cmd->subcmds[j]);
                }
                free(cmd->subcmds);
                free(cmd);
                return NULL;
            }
        }
    }
    else {
        free(cmd);
        return NULL;
    }
    
    return cmd;
}

// Construction d'une commandline à partir d'une cmd_t
static char* build_commandline_from_cmd(const cmd_t *cmd) {
    if (!cmd) return NULL;
    
    size_t buf_size = 1024;
    char *result = malloc(buf_size);
    if (!result) return NULL;
    
    if (cmd->type == CMD_SIMPLE) {
        result[0] = '\0';
        for (int i = 0; i < cmd->argc; i++) {
            size_t needed = strlen(result) + strlen(cmd->argv[i]) + 2;
            if (needed > buf_size) {
                buf_size = needed * 2;
                char *new_result = realloc(result, buf_size);
                if (!new_result) {
                    free(result);
                    return NULL;
                }
                result = new_result;
            }
            if (i > 0) strcat(result, " ");
            strcat(result, cmd->argv[i]);
        }
    }
    else if (cmd->type == CMD_SEQUENCE) {
        result[0] = '\0';
        
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            // Si la sous-commande est une séquence, ajouter des parenthèses
            bool need_parens = (cmd->subcmds[i]->type == CMD_SEQUENCE);
            
            if (need_parens) {
                strcat(result, "( ");
            }
            
            char *subcmd_str = build_commandline_from_cmd(cmd->subcmds[i]);
            if (!subcmd_str) {
                free(result);
                return NULL;
            }
            
            size_t needed = strlen(result) + strlen(subcmd_str) + 20;
            if (needed > buf_size) {
                buf_size = needed * 2;
                char *new_result = realloc(result, buf_size);
                if (!new_result) {
                    free(result);
                    free(subcmd_str);
                    return NULL;
                }
                result = new_result;
            }
            
            strcat(result, subcmd_str);
            free(subcmd_str);
            
            if (need_parens) {
                strcat(result, " )");
            }
            
            if (i < cmd->nb_subcmds - 1) {
                strcat(result, " ; ");
            }
        }
    }

    else if (cmd->type == CMD_PIPELINE) {
        result[0] = '\0';

        for (int i = 0; i < cmd->nb_subcmds; i++) {
            bool need_parens = (cmd->subcmds[i]->type != CMD_SIMPLE);
            
            if (need_parens) {
                strcat(result, "( ");
            }
            
            char *subcmd_str = build_commandline_from_cmd(cmd->subcmds[i]);
            if (!subcmd_str) {
                free(result);
                return NULL;
            }
            
            size_t needed = strlen(result) + strlen(subcmd_str) + 20;
            if (needed > buf_size) {
                buf_size = needed * 2;
                char *new_result = realloc(result, buf_size);
                if (!new_result) {
                    free(result);
                    free(subcmd_str);
                    return NULL;
                }
                result = new_result;
            }
            
            strcat(result, subcmd_str);
            free(subcmd_str);
            
            if (need_parens) {
                strcat(result, " )");
            }
            
            if (i < cmd->nb_subcmds - 1) {
                strcat(result, " | ");
            }
        }
    }
    else if (cmd->type == CMD_CONDITIONAL) {
        result[0] = '\0'; 

        strcat(result, "( if ");
        
        // Condition
        char *cond_str = build_commandline_from_cmd(cmd->subcmds[0]);
        if (!cond_str) {
            free(result);
            return NULL;
        }
        
        size_t needed = strlen(result) + strlen(cond_str) + 100;
        if (needed > buf_size) {
            buf_size = needed * 2;
            char *new_result = realloc(result, buf_size);
            if (!new_result) {
                free(result);
                free(cond_str);
                return NULL;
            }
            result = new_result;
        }
        
        strcat(result, cond_str);
        free(cond_str);
        
        // Le point-virgule est obligatoire après une commande simple
        if (cmd->subcmds[0]->type == CMD_SIMPLE) {
            strcat(result, " ;");
        }
        
        strcat(result, " then ");
        
        // Then
        char *then_str = build_commandline_from_cmd(cmd->subcmds[1]);
        if (!then_str) {
            free(result);
            return NULL;
        }
        
        needed = strlen(result) + strlen(then_str) + 100;
        if (needed > buf_size) {
            buf_size = needed * 2;
            char *new_result = realloc(result, buf_size);
            if (!new_result) {
                free(result);
                free(then_str);
                return NULL;
            }
            result = new_result;
        }
        
        strcat(result, then_str);
        free(then_str);
        
        // Else (optionnel)
        if (cmd->nb_subcmds == 3) {
            if (cmd->subcmds[1]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
            
            strcat(result, " else ");
            
            char *else_str = build_commandline_from_cmd(cmd->subcmds[2]);
            if (!else_str) {
                free(result);
                return NULL;
            }
            
            needed = strlen(result) + strlen(else_str) + 100;
            if (needed > buf_size) {
                buf_size = needed * 2;
                char *new_result = realloc(result, buf_size);
                if (!new_result) {
                    free(result);
                    free(else_str);
                    return NULL;
                }
                result = new_result;
            }
            
            strcat(result, else_str);
            free(else_str);
            
            if (cmd->subcmds[2]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
        } else {
            if (cmd->subcmds[1]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
        }
        
        strcat(result, " fi )");
    }
    
    return result;
}

// Lecture d'une réponse LIST
static int read_reply_list(int fd, reply_list_data_t **out) {
    uint32_t nb_tasks;
    if (read_uint32(fd, &nb_tasks) < 0) return -1;
    
    reply_list_data_t *data = malloc(sizeof(reply_list_data_t));
    if (!data) return -1;
    
    data->nb_tasks = (int)nb_tasks;
    data->tasks = calloc(nb_tasks, sizeof(*data->tasks));
    if (!data->tasks && nb_tasks > 0) {
        free(data);
        return -1;
    }
    
    uint32_t i;
    for (i = 0; i < nb_tasks; i++) {
        if (read_uint64(fd, &data->tasks[i].taskid) < 0) goto error;
        if (read_uint64(fd, &data->tasks[i].timing.minutes) < 0) goto error;
        if (read_uint32(fd, &data->tasks[i].timing.hours) < 0) goto error;
        if (read(fd, &data->tasks[i].timing.daysofweek, 1) != 1) goto error;
        
        // Lire la commande complète
        cmd_t *cmd = read_cmd_from_protocol(fd);
        if (!cmd) goto error;
        
        // Construire la commandline
        data->tasks[i].commandline = build_commandline_from_cmd(cmd);
        free_cmd(cmd);
        
        if (!data->tasks[i].commandline) goto error;
    }
    
    *out = data;
    return 0;
    
error:
    for (uint32_t j = 0; j < i; j++) {
        free(data->tasks[j].commandline);
    }
    free(data->tasks);
    free(data);
    return -1;
}

// Lecture d'une réponse TIMES_EXITCODES
static int read_reply_times(int fd, reply_times_data_t **out) {
    uint32_t nb_execs;
    if (read_uint32(fd, &nb_execs) < 0) return -1;
    
    reply_times_data_t *data = malloc(sizeof(reply_times_data_t));
    if (!data) return -1;
    
    data->nb_execs = (int)nb_execs;
    data->execs = calloc(nb_execs, sizeof(execution_t));
    if (!data->execs && nb_execs > 0) {
        free(data);
        return -1;
    }
    
    for (uint32_t i = 0; i < nb_execs; i++) {
        uint64_t time_be;
        if (read(fd, &time_be, sizeof(int64_t)) != sizeof(int64_t)) {
            free(data->execs);
            free(data);
            return -1;
        }
        data->execs[i].timestamp = (int64_t)be64toh(time_be);
        
        uint16_t exitcode_be;
        if (read(fd, &exitcode_be, sizeof(uint16_t)) != sizeof(uint16_t)) {
            free(data->execs);
            free(data);
            return -1;
        }
        data->execs[i].exitcode = be16toh(exitcode_be);
    }
    
    *out = data;
    return 0;
}

// Parser une liste de valeurs séparées par des virgules (ex: "0,3,6,9")
static void parse_timing_values(const char *str, uint64_t *bitmap64, uint32_t *bitmap32, uint8_t *bitmap8, int type) {
    if (!str) return;
    
    char *token, *saveptr;
    char *str_copy = strdup(str);
    
    token = strtok_r(str_copy, ",", &saveptr);
    while (token) {
        char *dash = strchr(token, '-');
        if (dash) {
            // Plage: "4-10"
            int start = atoi(token);
            int end = atoi(dash + 1);
            
            for (int i = start; i <= end; i++) {
                if (type == 0 && bitmap64) *bitmap64 |= (1ULL << i);
                else if (type == 1 && bitmap32) *bitmap32 |= (1U << i);
                else if (type == 2 && bitmap8) *bitmap8 |= (1U << i);
            }
        } else {
            // Valeur unique
            int val = atoi(token);
            if (type == 0 && bitmap64) *bitmap64 |= (1ULL << val);
            else if (type == 1 && bitmap32) *bitmap32 |= (1U << val);
            else if (type == 2 && bitmap8) *bitmap8 |= (1U << val);
        }
        
        token = strtok_r(NULL, ",", &saveptr);
    }
    
    free(str_copy);
}

// Affiche l'usage
void print_usage(const char *prog_name) {
    fprintf(stderr, "Usage: %s [OPTIONS]\n", prog_name);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -c [-m MINUTES] [-H HOURS] [-d DAYSOFWEEK] CMD [ARGS...]  Créer une tâche simple\n");
    fprintf(stderr, "  -s [-m MINUTES] [-H HOURS] [-d DAYSOFWEEK] TASKID...      Combinaison séquentielle\n");
    fprintf(stderr, "  -p [-m MINUTES] [-H HOURS] [-d DAYSOFWEEK] TASKID...      Combinaison en pipeline\n");
    fprintf(stderr, "  -i [-m MINUTES] [-H HOURS] [-d DAYSOFWEEK] TASKID...      Combinaison conditionnelle\n");
    fprintf(stderr, "  -n                                                         Tâche abstraite (sans horaire)\n");
    fprintf(stderr, "  -r TASKID                                                  Supprimer une tâche\n");
    fprintf(stderr, "  -l                                                         Liste des tâches\n");
    fprintf(stderr, "  -x TASKID                                                  Historique d'exécutions\n");
    fprintf(stderr, "  -o TASKID                                                  Sortie standard\n");
    fprintf(stderr, "  -e TASKID                                                  Erreur standard\n");
    fprintf(stderr, "  -q                                                         Arrêter le démon\n");
    fprintf(stderr, "  -P PIPES_DIR                                               Répertoire des tubes\n");
}

int main(int argc, char *argv[]) {
    // Répertoire des tubes
    char pipes_dir[PATH_MAX];
    
    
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
    snprintf(pipes_dir, PATH_MAX, "/tmp/%s/erraid/pipes", user);
    
    // Variables pour les options
    bool opt_list = false;
    bool opt_times = false;
    bool opt_stdout = false;
    bool opt_stderr = false;
    bool opt_terminate = false;
    bool opt_create = false;
    bool opt_sequence = false;
    bool opt_pipeline = false;
    bool opt_conditional = false;
    bool opt_remove = false;
    bool opt_abstract = false;
    
    char *minutes_str = NULL;
    char *hours_str = NULL;
    char *days_str = NULL;

    uint64_t taskid = 0;
    
    // Parser les options
    int opt;
    while ((opt = getopt(argc, argv, "lcspinr:x:o:e:qP:m:H:d:h")) != -1) {
        switch (opt) {
            case 'l':
                opt_list = true;
                break;
            case 'c':
                opt_create = true;
                break;
            case 's':
                opt_sequence = true;
                break;
            case 'p':
                opt_pipeline = true;
                break;
            case 'i':
                opt_conditional = true;
                break;
            case 'n':
                opt_abstract = true;
                break;
            case 'r':
                opt_remove = true;
                taskid = strtoull(optarg, NULL, 10);
                break;
            case 'x':
                opt_times = true;
                taskid = strtoull(optarg, NULL, 10);
                break;
            case 'o':
                opt_stdout = true;
                taskid = strtoull(optarg, NULL, 10);
                break;
            case 'e':
                opt_stderr = true;
                taskid = strtoull(optarg, NULL, 10);
                break;
            case 'q':
                opt_terminate = true;
                break;
            case 'P':
                snprintf(pipes_dir, PATH_MAX, "%s", optarg);
                break;
            case 'm':
                minutes_str = optarg;
                break;
            case 'H':
                hours_str = optarg;
                break;
            case 'd':
                days_str = optarg;
                break;
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                return 1;
        }
    }
    
    // Vérifier qu'une seule option est spécifiée
    int nb_opts = opt_list + opt_create + opt_sequence + opt_pipeline + opt_conditional + 
                  opt_remove + opt_times + opt_stdout + opt_stderr + opt_terminate;
    if (nb_opts != 1) {
        fprintf(stderr, "Error: specify exactly one operation\n");
        print_usage(argv[0]);
        return 1;
    }

    // Construire le timing
    timing_t timing = {0, 0, 0};
    
    if (opt_create || opt_sequence || opt_pipeline || opt_conditional) {
        if (opt_abstract) {
            // Tâche abstraite : tous les bits à 0
            timing.minutes = 0;
            timing.hours = 0;
            timing.daysofweek = 0;
        } else {
            // Timing par défaut : tous les bits à 1 (*)
            timing.minutes = (1ULL << 60) - 1;
            timing.hours = (1U << 24) - 1;
            timing.daysofweek = (1U << 7) - 1;
            
            // Parser les options de timing
            if (minutes_str) {
                timing.minutes = 0;
                parse_timing_values(minutes_str, &timing.minutes, NULL, NULL, 0);
            }
            if (hours_str) {
                timing.hours = 0;
                parse_timing_values(hours_str, NULL, &timing.hours, NULL, 1);
            }
            if (days_str) {
                timing.daysofweek = 0;
                parse_timing_values(days_str, NULL, NULL, &timing.daysofweek, 2);
            }
        }
    }
    
    // Ouvrir le tube de requête
    int request_fd = open_request_pipe_write(pipes_dir);
    if (request_fd < 0) {
        perror("open request pipe");
        fprintf(stderr, "Is the daemon running?\n");
        return 1;
    }
    
    // NOTE: On ouvre le tube de réponse APRÈS avoir envoyé la requête
    // pour éviter les problèmes de synchronisation avec le démon
    int reply_fd = -1;
    
    // Envoyer la requête
    int ret = 0;
    
    if (opt_list) {
        if (write_request_list(request_fd) < 0) {
            perror("write request");
            ret = 1;
            goto cleanup;
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype != ANSTYPE_OK) {
            fprintf(stderr, "Error: unexpected answer type\n");
            ret = 1;
            goto cleanup;
        }
        
        reply_list_data_t *data;
        if (read_reply_list(reply_fd, &data) < 0) {
            perror("read reply");
            ret = 1;
            goto cleanup;
        }
        
        // Afficher les tâches
        for (int i = 0; i < data->nb_tasks; i++) {
            printf("%lu: ", data->tasks[i].taskid);
            print_timing(&data->tasks[i].timing);
            printf(" %s\n", data->tasks[i].commandline);
            free(data->tasks[i].commandline);
        }
        
        free(data->tasks);
        free(data);
    }
    else if (opt_times) {
        if (write_request_times_exitcodes(request_fd, taskid) < 0) {
            perror("write request");
            ret = 1;
            goto cleanup;
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype == ANSTYPE_ERROR) {
            uint16_t errcode;
            if (read_uint16(reply_fd, &errcode) < 0) {
                perror("read error code");
                ret = 1;
                goto cleanup;
            }
            
            if (errcode == ERRCODE_NOT_FOUND) {
                fprintf(stderr, "Error: task %lu not found\n", taskid);
            } else {
                fprintf(stderr, "Error: unknown error code 0x%04X\n", errcode);
            }
            ret = 1;
            goto cleanup;
        }
        
        reply_times_data_t *data;
        if (read_reply_times(reply_fd, &data) < 0) {
            perror("read reply");
            ret = 1;
            goto cleanup;
        }
        
        // Afficher les exécutions
        for (int i = 0; i < data->nb_execs; i++) {
            time_t t = data->execs[i].timestamp;
            struct tm *tm = localtime(&t);
            char time_str[64];
            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm);
            
            uint16_t exitcode = data->execs[i].exitcode;
            if (exitcode == 0xFFFF) {
                printf("%s error\n", time_str);
            } else {
                printf("%s %u\n", time_str, exitcode);
            }
        }
        
        free(data->execs);
        free(data);
    }
    /*else if (opt_stdout || opt_stderr) {
        if (opt_stdout) {
            if (write_request_stdout(request_fd, taskid) < 0) {
                perror("write request");
                ret = 1;
                goto cleanup;
            }
        } else {
            if (write_request_stderr(request_fd, taskid) < 0) {
                perror("write request");
                ret = 1;
                goto cleanup;
            }
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype == ANSTYPE_ERROR) {
            uint16_t errcode;
            if (read_uint16(reply_fd, &errcode) < 0) {
                perror("read error code");
                ret = 1;
                goto cleanup;
            }
            
            if (errcode == ERRCODE_NOT_FOUND) {
                fprintf(stderr, "Error: task %lu not found\n", taskid);
            } else if (errcode == ERRCODE_NOT_RUN) {
                fprintf(stderr, "Error: task %lu has not been executed yet\n", taskid);
            } else {
                fprintf(stderr, "Error: unknown error code 0x%04X\n", errcode);
            }
            ret = 1;
            goto cleanup;
        }
        
        char *output = read_string(reply_fd);
        if (!output) {
            perror("read output");
            ret = 1;
            goto cleanup;
        }
        
        printf("%s", output);
        free(output);
    }*/
    else if (opt_stdout || opt_stderr) {
        if (opt_stdout) {
            if (write_request_stdout(request_fd, taskid) < 0) {
                perror("write request");
                ret = 1;
                goto cleanup;
            }
        } else {
            if (write_request_stderr(request_fd, taskid) < 0) {
                perror("write request");
                ret = 1;
                goto cleanup;
            }
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype == ANSTYPE_ERROR) {
            uint16_t errcode;
            if (read_uint16(reply_fd, &errcode) < 0) {
                perror("read error code");
                ret = 1;
                goto cleanup;
            }
            
            if (errcode == ERRCODE_NOT_FOUND) {
                fprintf(stderr, "Error: task %lu not found\n", taskid);
            } else if (errcode == ERRCODE_NOT_RUN) {
                fprintf(stderr, "Error: task %lu has not been executed yet\n", taskid);
            } else {
                fprintf(stderr, "Error: unknown error code 0x%04X\n", errcode);
            }
            ret = 1;
            goto cleanup;
        }
        
        // ⭐ CORRECTION: Lire données BINAIRES, pas string
        void *output_data = NULL;
        size_t output_size = 0;
        
        if (read_binary_data(reply_fd, &output_data, &output_size) < 0) {
            perror("read output");
            ret = 1;
            goto cleanup;
        }
        
        // ⭐ Écrire sur stdout avec write(), pas printf()
        if (output_size > 0) {
            size_t written = 0;
            while (written < output_size) {
                ssize_t n = write(STDOUT_FILENO, (char*)output_data + written, output_size - written);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    perror("write stdout");
                    break;
                }
                written += n;
            }
        }
        
        free(output_data);
    }
    else if (opt_terminate) {
        if (write_request_terminate(request_fd) < 0) {
            perror("write request");
            ret = 1;
            goto cleanup;
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype != ANSTYPE_OK) {
            fprintf(stderr, "Error: unexpected answer type\n");
            ret = 1;
            goto cleanup;
        }
        
        printf("Daemon terminated\n");
    }
    else if (opt_create) {
        // Récupérer les arguments de la commande (après optind)
        int cmd_argc = argc - optind;
        if (cmd_argc < 1) {
            fprintf(stderr, "Error: no command specified\n");
            ret = 1;
            goto cleanup;
        }
        
        char **cmd_argv = &argv[optind];
        
        if (write_request_create(request_fd, &timing, cmd_argv, cmd_argc) < 0) {
            perror("write request");
            ret = 1;
            goto cleanup;
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype != ANSTYPE_OK) {
            fprintf(stderr, "Error: failed to create task\n");
            ret = 1;
            goto cleanup;
        }
        
        uint64_t new_taskid;
        if (read_uint64(reply_fd, &new_taskid) < 0) {
            perror("read taskid");
            ret = 1;
            goto cleanup;
        }
        
        printf("%lu\n", new_taskid);
    }
    else if (opt_sequence || opt_pipeline || opt_conditional) {
        // Récupérer les taskids des arguments (après optind)
        int nb_taskids = argc - optind;
        
        // Valider le nombre d'arguments selon le type
        if (opt_conditional) {
            if (nb_taskids < 2 || nb_taskids > 3) {
                fprintf(stderr, "Error: conditional requires 2 or 3 task IDs\n");
                ret = 1;
                goto cleanup;
            }
        } else {
            if (nb_taskids < 2) {
                fprintf(stderr, "Error: combine requires at least 2 task IDs\n");
                ret = 1;
                goto cleanup;
            }
        }
        
        uint64_t *taskids = malloc(nb_taskids * sizeof(uint64_t));
        if (!taskids) {
            perror("malloc");
            ret = 1;
            goto cleanup;
        }
        
        for (int i = 0; i < nb_taskids; i++) {
            taskids[i] = strtoull(argv[optind + i], NULL, 10);
        }
        
        // Déterminer le type de combinaison
        uint16_t combine_type;
        if (opt_sequence) {
            combine_type = CMD_SEQUENCE;
        } else if (opt_pipeline) {
            combine_type = CMD_PIPELINE;
        } else {
            combine_type = CMD_CONDITIONAL;
        }
        
        if (write_request_combine(request_fd, &timing, combine_type, taskids, nb_taskids) < 0) {
            perror("write request");
            free(taskids);
            ret = 1;
            goto cleanup;
        }
        
        free(taskids);
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype == ANSTYPE_ERROR) {
            uint16_t errcode;
            if (read_uint16(reply_fd, &errcode) < 0) {
                perror("read error code");
                ret = 1;
                goto cleanup;
            }
            
            if (errcode == ERRCODE_NOT_FOUND) {
                fprintf(stderr, "Error: one or more tasks not found\n");
            } else {
                fprintf(stderr, "Error: unknown error code 0x%04X\n", errcode);
            }
            ret = 1;
            goto cleanup;
        }
        
        uint64_t new_taskid;
        if (read_uint64(reply_fd, &new_taskid) < 0) {
            perror("read taskid");
            ret = 1;
            goto cleanup;
        }
        
        printf("%lu\n", new_taskid);
    }
    else if (opt_remove) {
        if (write_request_remove(request_fd, taskid) < 0) {
            perror("write request");
            ret = 1;
            goto cleanup;
        }
        
        // Ouvrir le tube de réponse après l'envoi de la requête
        reply_fd = open_reply_pipe_read(pipes_dir);
        if (reply_fd < 0) {
            perror("open reply pipe");
            ret = 1;
            goto cleanup;
        }
        
        // Lire la réponse
        uint16_t anstype;
        if (read_uint16(reply_fd, &anstype) < 0) {
            perror("read answer type");
            ret = 1;
            goto cleanup;
        }
        
        if (anstype == ANSTYPE_ERROR) {
            uint16_t errcode;
            if (read_uint16(reply_fd, &errcode) < 0) {
                perror("read error code");
                ret = 1;
                goto cleanup;
            }
            
            if (errcode == ERRCODE_NOT_FOUND) {
                fprintf(stderr, "Error: task %lu not found\n", taskid);
            } else {
                fprintf(stderr, "Error: unknown error code 0x%04X\n", errcode);
            }
            ret = 1;
            goto cleanup;
        }
        
        // Succès : pas de message (comme dans l'exemple)
    }
    
cleanup:
    close(request_fd);
    if (reply_fd >= 0) close(reply_fd);
    return ret;
}
