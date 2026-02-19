#ifndef TASK_H
#define TASK_H

#include "common.h" 
#include "timing.h"
#include <stdint.h>
#include <stdbool.h>
#include <time.h>

// Types de commandes
#define CMD_SIMPLE   0x5349  // 'SI' en ASCII
#define CMD_SEQUENCE 0x5351  // 'SQ' en ASCII

// Structure de commande (récursive)
typedef struct cmd {
    uint16_t type;
    
    // Si simple (CMD_SIMPLE)
    char **argv;
    int argc;
    
    // Si séquence (CMD_SEQUENCE)
    struct cmd **subcmds;
    int nb_subcmds;
} cmd_t;

// Structure de tâche
typedef struct {
    uint64_t taskid;
    cmd_t *cmd;
    timing_t timing;
    time_t next_execution;
    char task_dir[PATH_MAX];  // chemin vers tasks/TASKID

    // Pour l'exécution asynchrone
    pid_t running_pid;        // PID du processus en cours, ou 0 si aucun
    time_t start_time;        // Timestamp du début de l'exécution en cours
} task_t;

// Lecture d'une commande depuis un répertoire cmd/
cmd_t* read_cmd(const char *cmd_dir);

// Lecture d'une tâche complète
task_t* read_task(const char *tasks_dir, uint64_t taskid);

// Chargement de toutes les tâches
task_t** load_all_tasks(const char *tasks_dir, int *nb_tasks);

// Libération mémoire
void free_cmd(cmd_t *cmd);
void free_task(task_t *task);
void free_tasks(task_t **tasks, int nb_tasks);

// Affichage (pour debug)
void print_cmd(const cmd_t *cmd, int indent);
void print_task(const task_t *task);

// Écriture d'une commande dans un répertoire
int write_cmd_to_disk(const char *cmd_dir, const cmd_t *cmd);

// Écriture d'une tâche complète sur disque
int write_task_to_disk(const char *tasks_dir, const task_t *task);

// Création d'une nouvelle tâche
task_t* create_task(uint64_t taskid, const timing_t *timing, cmd_t *cmd);

// Suppression d'une tâche du disque
int remove_task_from_disk(const char *tasks_dir, uint64_t taskid);

// Trouver le prochain taskid disponible
uint64_t get_next_taskid(const char *tasks_dir);


#endif
