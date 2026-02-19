#include "../include/communication.h"
#include "../include/serialization.h"
#include "../include/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <endian.h>

// Création des tubes nommés
int create_pipes(const char *pipes_dir) {
    // Créer le répertoire si nécessaire
    if (mkdir(pipes_dir, 0755) < 0 && errno != EEXIST) {
        perror("mkdir pipes_dir");
        return -1;
    }
    
    char request_path[PATH_MAX];
    char reply_path[PATH_MAX];
    snprintf(request_path, PATH_MAX, "%s/%s", pipes_dir, REQUEST_PIPE_NAME);
    snprintf(reply_path, PATH_MAX, "%s/%s", pipes_dir, REPLY_PIPE_NAME);
    
    // Créer le tube de requête
    if (mkfifo(request_path, 0666) < 0 && errno != EEXIST) {
        perror("mkfifo request");
        return -1;
    }
    
    // Créer le tube de réponse
    if (mkfifo(reply_path, 0666) < 0 && errno != EEXIST) {
        perror("mkfifo reply");
        return -1;
    }
    
    return 0;
}

// Ouverture des tubes (côté lecture/écriture)
int open_request_pipe_read(const char *pipes_dir) {
    char path[PATH_MAX];
    snprintf(path, PATH_MAX, "%s/%s", pipes_dir, REQUEST_PIPE_NAME);
    return open(path, O_RDONLY | O_NONBLOCK);
}

int open_request_pipe_write(const char *pipes_dir) {
    char path[PATH_MAX];
    snprintf(path, PATH_MAX, "%s/%s", pipes_dir, REQUEST_PIPE_NAME);
    return open(path, O_WRONLY);
}

int open_reply_pipe_read(const char *pipes_dir) {
    char path[PATH_MAX];
    snprintf(path, PATH_MAX, "%s/%s", pipes_dir, REPLY_PIPE_NAME);
    // Ouvrir en mode bloquant - le client bloque jusqu'à ce que le démon ouvre pour écriture
    return open(path, O_RDONLY);
}

int open_reply_pipe_write(const char *pipes_dir) {
    char path[PATH_MAX];
    snprintf(path, PATH_MAX, "%s/%s", pipes_dir, REPLY_PIPE_NAME);
    // Ouvrir en mode bloquant - le démon bloque jusqu'à ce que le client ouvre pour lecture
    return open(path, O_WRONLY);
}

// Lecture d'une requête (côté démon)
int read_request(int fd, uint16_t *opcode, void **data) {
    if (read_uint16(fd, opcode) < 0) {
        return -1;
    }
    
    *data = NULL;
    
    switch (*opcode) {
        case OPCODE_LIST:
        case OPCODE_TERMINATE:
            // Pas de données supplémentaires
            break;
            
        case OPCODE_TIMES_EXITCODES:
        case OPCODE_STDOUT:
        case OPCODE_STDERR:
        case OPCODE_REMOVE: {
            // Lire TASKID
            uint64_t *taskid = malloc(sizeof(uint64_t));
            if (!taskid || read_uint64(fd, taskid) < 0) {
                free(taskid);
                return -1;
            }
            *data = taskid;
            break;
        }
        case OPCODE_CREATE: {
            // Lire TIMING et ARGUMENTS
            request_create_data_t *req = malloc(sizeof(request_create_data_t));
            if (!req) return -1;
            
            // Lire TIMING
            if (read_uint64(fd, &req->timing.minutes) < 0 ||
                read_uint32(fd, &req->timing.hours) < 0 ||
                read(fd, &req->timing.daysofweek, 1) != 1) {
                free(req);
                return -1;
            }
            
            // Lire ARGUMENTS
            req->argv = read_arguments(fd, &req->argc);
            if (!req->argv) {
                free(req);
                return -1;
            }
            
            *data = req;
            break;
        }
        
        case OPCODE_COMBINE: {
            // Lire TIMING, TYPE, NBTASKS, TASKID[]
            request_combine_data_t *req = malloc(sizeof(request_combine_data_t));
            if (!req) return -1;
            
            // Lire TIMING
            if (read_uint64(fd, &req->timing.minutes) < 0 ||
                read_uint32(fd, &req->timing.hours) < 0 ||
                read(fd, &req->timing.daysofweek, 1) != 1) {
                free(req);
                return -1;
            }
            
            // Lire TYPE
            if (read_uint16(fd, &req->type) < 0) {
                free(req);
                return -1;
            }
            
            // Lire NBTASKS
            uint32_t nb_tasks;
            if (read_uint32(fd, &nb_tasks) < 0) {
                free(req);
                return -1;
            }
            req->nb_tasks = (int)nb_tasks;
            
            // Lire TASKID[]
            req->taskids = malloc(nb_tasks * sizeof(uint64_t));
            if (!req->taskids) {
                free(req);
                return -1;
            }
            
            for (uint32_t i = 0; i < nb_tasks; i++) {
                if (read_uint64(fd, &req->taskids[i]) < 0) {
                    free(req->taskids);
                    free(req);
                    return -1;
                }
            }
            
            *data = req;
            break;
        }
        
        default:
            fprintf(stderr, "Unknown opcode: 0x%04X\n", *opcode);
            return -1;
    }
    
    return 0;
}


static char* cmd_to_string(const cmd_t *cmd) {
    if (!cmd) return NULL;
    
    char *result = malloc(4096);  // Buffer suffisant
    if (!result) return NULL;
    result[0] = '\0';
    
    if (cmd->type == CMD_SIMPLE) {
        // Commande simple : "echo coucou"
        for (int i = 0; i < cmd->argc; i++) {
            if (i > 0) strcat(result, " ");
            strcat(result, cmd->argv[i]);
        }
    }
    else if (cmd->type == CMD_SEQUENCE) {
        // Séquence : "( CMD1 ; CMD2 ; ... )"
        strcat(result, "( ");
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            if (i > 0) strcat(result, " ; ");
            char *subcmd_str = cmd_to_string(cmd->subcmds[i]);
            if (subcmd_str) {
                strcat(result, subcmd_str);
                free(subcmd_str);
            }
        }
        strcat(result, " )");
    }
    else if (cmd->type == CMD_PIPELINE) {
        // Pipeline : "( CMD1 | CMD2 | ... )"
        strcat(result, "( ");
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            if (i > 0) strcat(result, " | ");
            char *subcmd_str = cmd_to_string(cmd->subcmds[i]);
            if (subcmd_str) {
                strcat(result, subcmd_str);
                free(subcmd_str);
            }
        }
        strcat(result, " )");
    }
    else if (cmd->type == CMD_CONDITIONAL) {
        // Conditionnelle : "( if CMD1 ; then CMD2 ; else CMD3 ; fi )"
        strcat(result, "( if ");
        
        // Condition
        char *cond_str = cmd_to_string(cmd->subcmds[0]);
        if (cond_str) {
            strcat(result, cond_str);
            free(cond_str);
        }
        
        // Ajouter ";" seulement si c'est une commande simple
        if (cmd->subcmds[0]->type == CMD_SIMPLE) {
            strcat(result, " ;");
        }
        
        strcat(result, " then ");
        
        // Then
        char *then_str = cmd_to_string(cmd->subcmds[1]);
        if (then_str) {
            strcat(result, then_str);
            free(then_str);
        }
        
        // Else (optionnel)
        if (cmd->nb_subcmds == 3) {
            // Ajouter ";" seulement si c'est une commande simple
            if (cmd->subcmds[1]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
            
            strcat(result, " else ");
            
            char *else_str = cmd_to_string(cmd->subcmds[2]);
            if (else_str) {
                strcat(result, else_str);
                free(else_str);
            }
            
            // Ajouter ";" seulement si c'est une commande simple
            if (cmd->subcmds[2]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
        }
        else {
            // Pas de else : ajouter ";" après then si commande simple
            if (cmd->subcmds[1]->type == CMD_SIMPLE) {
                strcat(result, " ;");
            }
        }
        
        strcat(result, " fi )");
    }
    
    return result;
}



// Lecture récursive d'une commande dans le protocole
static cmd_t* read_cmd_from_protocol(int fd) {
    uint16_t type;
    if (read_uint16(fd, &type) < 0) return NULL;
    
    cmd_t *cmd = malloc(sizeof(cmd_t));
    if (!cmd) return NULL;
    cmd->type = type;
    
    if (type == CMD_SIMPLE) {
        // Lire ARGUMENTS
        cmd->argv = read_arguments(fd, &cmd->argc);
        if (!cmd->argv) {
            free(cmd);
            return NULL;
        }
        cmd->subcmds = NULL;
        cmd->nb_subcmds = 0;
    }
    else if (type == CMD_SEQUENCE || type == CMD_PIPELINE || type == CMD_CONDITIONAL) {
        // Lire NBCMDS
        uint32_t nb_cmds;
        if (read_uint32(fd, &nb_cmds) < 0) {
            free(cmd);
            return NULL;
        }
        
        cmd->nb_subcmds = (int)nb_cmds;
        cmd->subcmds = malloc(nb_cmds * sizeof(cmd_t*));
        if (!cmd->subcmds) {
            free(cmd);
            return NULL;
        }
        
        // Lire chaque sous-commande récursivement
        for (uint32_t i = 0; i < nb_cmds; i++) {
            cmd->subcmds[i] = read_cmd_from_protocol(fd);
            if (!cmd->subcmds[i]) {
                // Libérer les sous-commandes déjà lues
                for (uint32_t j = 0; j < i; j++) {
                    free_cmd(cmd->subcmds[j]);
                }
                free(cmd->subcmds);
                free(cmd);
                return NULL;
            }
        }
        
        cmd->argv = NULL;
        cmd->argc = 0;
    }
    else {
        free(cmd);
        return NULL;
    }
    
    return cmd;
}



// Écriture récursive d'une commande dans le protocole
static int write_cmd_to_protocol(int fd, const cmd_t *cmd) {
    if (!cmd) return -1;
    
    // Écrire TYPE
    if (write_uint16(fd, cmd->type) < 0) return -1;
    
    if (cmd->type == CMD_SIMPLE) {
        // Écrire ARGC
        if (write_uint32(fd, (uint32_t)cmd->argc) < 0) return -1;
        
        // Écrire chaque argument
        for (int i = 0; i < cmd->argc; i++) {
            if (write_string(fd, cmd->argv[i]) < 0) return -1;
        }
    }
    else if (cmd->type == CMD_SEQUENCE || cmd->type == CMD_PIPELINE || cmd->type == CMD_CONDITIONAL) {
        // Écrire NBCMDS
        if (write_uint32(fd, (uint32_t)cmd->nb_subcmds) < 0) return -1;
        
        // Écrire chaque sous-commande récursivement
        for (int i = 0; i < cmd->nb_subcmds; i++) {
            if (write_cmd_to_protocol(fd, cmd->subcmds[i]) < 0) return -1;
        }
    }
    else {
        return -1;
    }
    
    return 0;
}


// Écriture de la réponse OK LIST
int write_reply_ok_list(int fd, task_t **tasks, int nb_tasks) {
    // ANSTYPE
    if (write_uint16(fd, ANSTYPE_OK) < 0) return -1;
    
    // NBTASKS
    if (write_uint32(fd, (uint32_t)nb_tasks) < 0) return -1;
    
    // Pour chaque tâche
    for (int i = 0; i < nb_tasks; i++) {
        // TASKID
        if (write_uint64(fd, &tasks[i]->taskid) < 0) return -1;
        
        // TIMING
        uint64_t minutes_be = htobe64(tasks[i]->timing.minutes);
        if (write(fd, &minutes_be, sizeof(uint64_t)) != sizeof(uint64_t)) return -1;
        
        uint32_t hours_be = htobe32(tasks[i]->timing.hours);
        if (write(fd, &hours_be, sizeof(uint32_t)) != sizeof(uint32_t)) return -1;
        
        if (write(fd, &tasks[i]->timing.daysofweek, 1) != 1) return -1;
        
        // COMMAND (structure complète, pas string !)
        if (write_cmd_to_protocol(fd, tasks[i]->cmd) < 0) return -1;
    }
    
    return 0;
}



// Écriture de la réponse OK avec TASKID
int write_reply_ok_taskid(int fd, uint64_t taskid) {
    if (write_uint16(fd, ANSTYPE_OK) < 0) return -1;
    if (write_uint64(fd, &taskid) < 0) return -1;
    return 0;
}

// Écriture de la réponse OK vide
int write_reply_ok_empty(int fd) {
    return write_uint16(fd, ANSTYPE_OK);
}

// Écriture de la réponse OK TIMES_EXITCODES
int write_reply_ok_times_exitcodes(int fd, execution_t *execs, int nb_execs) {
    if (write_uint16(fd, ANSTYPE_OK) < 0) return -1;
    if (write_uint32(fd, (uint32_t)nb_execs) < 0) return -1;
    
    for (int i = 0; i < nb_execs; i++) {
        uint64_t time_be = htobe64((uint64_t)execs[i].timestamp);
        if (write(fd, &time_be, sizeof(int64_t)) != sizeof(int64_t)) return -1;
        
        uint16_t exitcode_be = htobe16(execs[i].exitcode);
        if (write(fd, &exitcode_be, sizeof(uint16_t)) != sizeof(uint16_t)) return -1;
    }
    
    return 0;
}

// Écriture de la réponse OK OUTPUT (stdout/stderr)
/*int write_reply_ok_output(int fd, const char *output) {
    if (write_uint16(fd, ANSTYPE_OK) < 0) return -1;
    return write_string(fd, output);
}*/
int write_reply_ok_output(int fd, const char *output, size_t output_size) {
    if (write_uint16(fd, ANSTYPE_OK) < 0) return -1;
    return write_binary_data(fd, output, output_size);
}

// Écriture d'une réponse ERROR
int write_reply_error(int fd, uint16_t errcode) {
    if (write_uint16(fd, ANSTYPE_ERROR) < 0) return -1;
    return write_uint16(fd, errcode);
}

// Écriture des requêtes (côté client)
int write_request_list(int fd) {
    return write_uint16(fd, OPCODE_LIST);
}

int write_request_times_exitcodes(int fd, uint64_t taskid) {
    if (write_uint16(fd, OPCODE_TIMES_EXITCODES) < 0) return -1;
    return write_uint64(fd, &taskid);
}

int write_request_stdout(int fd, uint64_t taskid) {
    if (write_uint16(fd, OPCODE_STDOUT) < 0) return -1;
    return write_uint64(fd, &taskid);
}

int write_request_stderr(int fd, uint64_t taskid) {
    if (write_uint16(fd, OPCODE_STDERR) < 0) return -1;
    return write_uint64(fd, &taskid);
}

int write_request_terminate(int fd) {
    return write_uint16(fd, OPCODE_TERMINATE);
}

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

// Lecture d'une réponse (côté client)
int read_reply(int fd, uint16_t *anstype, void **data) {
    if (read_uint16(fd, anstype) < 0) {
        return -1;
    }
    
    *data = NULL;
    
    if (*anstype == ANSTYPE_ERROR) {
        uint16_t *errcode = malloc(sizeof(uint16_t));
        if (!errcode || read_uint16(fd, errcode) < 0) {
            free(errcode);
            return -1;
        }
        *data = errcode;
        return 0;
    }
    
    // Pour les réponses OK vides (REMOVE, TERMINATE)
    // *data reste NULL
    
    return 0;
}

// Lecture spécifique pour LIST
// int read_reply_list(int fd, reply_list_data_t **out) {
//     uint32_t nb_tasks;
//     if (read_uint32(fd, &nb_tasks) < 0) return -1;
    
//     reply_list_data_t *data = malloc(sizeof(reply_list_data_t));
//     if (!data) return -1;
    
//     data->nb_tasks = (int)nb_tasks;
//     data->tasks = malloc(nb_tasks * sizeof(*data->tasks));
//     if (!data->tasks && nb_tasks > 0) {
//         free(data);
//         return -1;
//     }
    
//     uint32_t i;
//     for (i = 0; i < nb_tasks; i++) {
//         if (read_uint64(fd, &data->tasks[i].taskid) < 0) goto error;
//         if (read_uint64(fd, &data->tasks[i].timing.minutes) < 0) goto error;
//         if (read_uint32(fd, &data->tasks[i].timing.hours) < 0) goto error;
//         if (read(fd, &data->tasks[i].timing.daysofweek, 1) != 1) goto error;

        
//         data->tasks[i].commandline = read_string(fd);
//         if (!data->tasks[i].commandline) goto error;
//     }
    
//     *out = data;
//     return 0;
    
// error:
//     for (uint32_t j = 0; j < i; j++) {
//         free(data->tasks[j].commandline);
//     }
//     free(data->tasks);
//     free(data);
//     return -1;
// }

int read_reply_list(int fd, reply_list_data_t **out) {
    uint32_t nb_tasks;
    if (read_uint32(fd, &nb_tasks) < 0) return -1;
    
    reply_list_data_t *data = malloc(sizeof(reply_list_data_t));
    if (!data) return -1;
    
    data->nb_tasks = (int)nb_tasks;
    data->tasks = malloc(nb_tasks * sizeof(*data->tasks));
    if (!data->tasks && nb_tasks > 0) {
        free(data);
        return -1;
    }
    
    uint32_t i;
    for (i = 0; i < nb_tasks; i++) {
        // Lire TASKID
        if (read_uint64(fd, &data->tasks[i].taskid) < 0) goto error;
        
        // Lire TIMING
        if (read_uint64(fd, &data->tasks[i].timing.minutes) < 0) goto error;
        if (read_uint32(fd, &data->tasks[i].timing.hours) < 0) goto error;
        if (read(fd, &data->tasks[i].timing.daysofweek, 1) != 1) goto error;
        
        // Lire la commande complète
        cmd_t *cmd = read_cmd_from_protocol(fd);
        if (!cmd) goto error;
        
        // Convertir la commande en string pour l'affichage
        data->tasks[i].commandline = cmd_to_string(cmd);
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

// Lecture spécifique pour TIMES_EXITCODES
int read_reply_times(int fd, reply_times_data_t **out) {
    uint32_t nb_execs;
    if (read_uint32(fd, &nb_execs) < 0) return -1;
    
    reply_times_data_t *data = malloc(sizeof(reply_times_data_t));
    if (!data) return -1;
    
    data->nb_execs = (int)nb_execs;
    data->execs = malloc(nb_execs * sizeof(execution_t));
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

// Lecture spécifique pour OUTPUT (stdout/stderr)
// int read_reply_output(int fd, char **out) {
//     *out = read_string(fd);
//     return (*out) ? 0 : -1;
// }
// APRÈS
int read_reply_output(int fd, char **out, size_t *size_out) {
    void *data;
    size_t size;
    if (read_binary_data(fd, &data, &size) < 0) {
        return -1;
    }
    
    // Ajouter un \0 terminal pour faciliter l'affichage
    char *str = malloc(size + 1);
    if (!str) {
        free(data);
        return -1;
    }
    
    if (size > 0) {
        memcpy(str, data, size);
    }
    str[size] = '\0';
    
    free(data);
    *out = str;
    if (size_out) *size_out = size;
    
    return 0;
}


void free_reply_data(uint16_t anstype, void *data) {
    if (!data) return;
    
    if (anstype == ANSTYPE_ERROR) {
        free(data);
    }
}



int write_request_create(int fd, const timing_t *timing, char **argv, int argc) {
    if (write_uint16(fd, OPCODE_CREATE) < 0) return -1;
    
    // Écrire TIMING
    uint64_t minutes_be = htobe64(timing->minutes);
    if (write(fd, &minutes_be, sizeof(uint64_t)) != sizeof(uint64_t)) return -1;
    
    uint32_t hours_be = htobe32(timing->hours);
    if (write(fd, &hours_be, sizeof(uint32_t)) != sizeof(uint32_t)) return -1;
    
    if (write(fd, &timing->daysofweek, 1) != 1) return -1;
    
    // Écrire ARGUMENTS
    if (write_uint32(fd, (uint32_t)argc) < 0) return -1;
    
    for (int i = 0; i < argc; i++) {
        if (write_string(fd, argv[i]) < 0) return -1;
    }
    
    return 0;
}

int write_request_combine(int fd, const timing_t *timing, uint16_t type, 
                          uint64_t *taskids, int nb_tasks) {
    if (write_uint16(fd, OPCODE_COMBINE) < 0) return -1;
    
    // Écrire TIMING
    uint64_t minutes_be = htobe64(timing->minutes);
    if (write(fd, &minutes_be, sizeof(uint64_t)) != sizeof(uint64_t)) return -1;
    
    uint32_t hours_be = htobe32(timing->hours);
    if (write(fd, &hours_be, sizeof(uint32_t)) != sizeof(uint32_t)) return -1;
    
    if (write(fd, &timing->daysofweek, 1) != 1) return -1;
    
    // Écrire TYPE
    if (write_uint16(fd, type) < 0) return -1;
    
    // Écrire NBTASKS
    if (write_uint32(fd, (uint32_t)nb_tasks) < 0) return -1;
    
    // Écrire TASKID[]
    for (int i = 0; i < nb_tasks; i++) {
        if (write_uint64(fd, &taskids[i]) < 0) return -1;
    }
    
    return 0;
}

int write_request_remove(int fd, uint64_t taskid) {
    if (write_uint16(fd, OPCODE_REMOVE) < 0) return -1;
    return write_uint64(fd, &taskid);
}

void free_request_data(uint16_t opcode, void *data) {
    if (!data) return;
    
    if (opcode == OPCODE_CREATE) {
        request_create_data_t *req = (request_create_data_t*)data;
        if (req->argv) {
            for (int i = 0; i < req->argc; i++) {
                free(req->argv[i]);
            }
            free(req->argv);
        }
        free(req);
    }
    else if (opcode == OPCODE_COMBINE) {
        request_combine_data_t *req = (request_combine_data_t*)data;
        free(req->taskids);
        free(req);
    }
    else {
        free(data);
    }
}