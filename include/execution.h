#ifndef EXECUTION_H
#define EXECUTION_H

#include "task.h"

// Lance une tâche en arrière-plan (asynchrone)
// Retourne 0 en cas de succès, -1 en cas d'erreur
// Le PID est stocké dans task->running_pid
int start_task_async(task_t *task);

// Vérifie si des tâches en cours sont terminées et collecte leurs résultats
// Retourne le nombre de tâches terminées
int check_running_tasks(task_t **tasks, int nb_tasks);

// Exécute une tâche et met à jour les logs (version synchrone pour compatibilité)
// Retourne le code de retour de la commande, ou -1 en cas d'erreur
int execute_task(task_t *task);

// Enregistre une exécution dans times-exitcodes
int log_execution(const char *task_dir, time_t timestamp, int exitcode);

#endif
