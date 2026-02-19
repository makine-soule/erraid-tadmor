#ifndef COMMUNICATION_H
#define COMMUNICATION_H

#include "common.h"
#include "task.h"
#include <stdint.h>

// Opcodes des requêtes (client -> démon)
#define OPCODE_LIST            0x4C53  // 'LS'
#define OPCODE_CREATE          0x4352  // 'CR'
#define OPCODE_COMBINE         0x4342  // 'CB'
#define OPCODE_REMOVE          0x524D  // 'RM'
#define OPCODE_TIMES_EXITCODES 0x5458  // 'TX'
#define OPCODE_STDOUT          0x534F  // 'SO'
#define OPCODE_STDERR          0x5345  // 'SE'
#define OPCODE_TERMINATE       0x544D  // 'TM'

// Types de réponse (démon -> client)
#define ANSTYPE_OK    0x4F4B  // 'OK'
#define ANSTYPE_ERROR 0x4552  // 'ER'

// Codes d'erreur
#define ERRCODE_NOT_FOUND 0x4E46  // 'NF'
#define ERRCODE_NOT_RUN   0x4E52  // 'NR'

// Noms des tubes
#define REQUEST_PIPE_NAME  "erraid-request-pipe"
#define REPLY_PIPE_NAME    "erraid-reply-pipe"

// Structure pour une exécution (pour TIMES_EXITCODES)
typedef struct {
    int64_t timestamp;
    uint16_t exitcode;
} execution_t;

// Structures pour les données de requête CREATE
typedef struct {
    timing_t timing;
    int argc;
    char **argv;
} request_create_data_t;

// Structure pour les données de requête COMBINE
typedef struct {
    timing_t timing;
    uint16_t type;
    int nb_tasks;
    uint64_t *taskids;
} request_combine_data_t;


// Écriture d'une requête (côté client) - nouvelles
int write_request_create(int fd, const timing_t *timing, char **argv, int argc);
int write_request_combine(int fd, const timing_t *timing, uint16_t type, 
                          uint64_t *taskids, int nb_tasks);
int write_request_remove(int fd, uint64_t taskid);

// Libération des données de requête
void free_request_data(uint16_t opcode, void *data);

// Fonction pour créer les tubes nommés (côté démon)
int create_pipes(const char *pipes_dir);

// Fonction pour ouvrir les tubes (côté client et démon)
int open_request_pipe_read(const char *pipes_dir);
int open_request_pipe_write(const char *pipes_dir);
int open_reply_pipe_read(const char *pipes_dir);
int open_reply_pipe_write(const char *pipes_dir);

// Lecture d'une requête (côté démon)
int read_request(int fd, uint16_t *opcode, void **data);

// Écriture d'une réponse (côté démon)
int write_reply_ok_list(int fd, task_t **tasks, int nb_tasks);
int write_reply_ok_taskid(int fd, uint64_t taskid);
int write_reply_ok_empty(int fd);
int write_reply_ok_times_exitcodes(int fd, execution_t *execs, int nb_execs);
//int write_reply_ok_output(int fd, const char *output);
int write_reply_ok_output(int fd, const char *output, size_t output_size);
int write_reply_error(int fd, uint16_t errcode);

// Écriture d'une requête (côté client)
int write_request_list(int fd);
int write_request_times_exitcodes(int fd, uint64_t taskid);
int write_request_stdout(int fd, uint64_t taskid);
int write_request_stderr(int fd, uint64_t taskid);
int write_request_terminate(int fd);

// Lecture d'une réponse (côté client)
int read_reply(int fd, uint16_t *anstype, void **data);

// Lecture spécifique pour OUTPUT (stdout/stderr)
int read_reply_output(int fd, char **out, size_t *size_out);

// Libération des données de réponse
void free_reply_data(uint16_t anstype, void *data);

#endif
