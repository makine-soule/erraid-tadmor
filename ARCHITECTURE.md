# Architecture logicielle du projet erraid/tadmor

### Vue d'ensemble

Le projet est organisé selon une architecture client-serveur où :
- Le **démon (erraid)** est le serveur : il maintient l'état des tâches, les exécute et répond aux requêtes
- Le **client (tadmor)** est éphémère : il envoie une requête, attend la réponse, affiche le résultat et termine

La communication utilise des tubes nommés (named pipes) pour un échange de messages binaires sérialisés.

### Modules et responsabilités

Le code est organisé en modules distincts avec des responsabilités clairement définies :

#### 1. Module de sérialisation (`serialization.c/h`)

**Responsabilité** : Conversion des données entre représentation mémoire et format binaire big-endian.

**Fonctions principales** :
- `read_uint16/32/64()` : lecture d'entiers depuis un descripteur de fichier
- `write_uint16/32/64()` : écriture d'entiers vers un descripteur de fichier
- `read_string()` : lecture d'une chaîne (LENGTH + DATA)
- `write_string()` : écriture d'une chaîne
- `read_arguments()` : lecture d'un tableau d'arguments (ARGC + ARGV[])

**Stratégie** : Toutes les fonctions gèrent les lectures/écritures partielles en boucle pour garantir la transmission complète des données, particulièrement important pour les uint64 qui peuvent nécessiter plusieurs appels système `read()`.

**Justification du choix** : La sérialisation est isolée dans un module dédié pour :
- Garantir la cohérence du format sur tout le système
- Faciliter les tests et la maintenance
- Permettre une évolution du protocole sans impacter le reste du code

#### 2. Module de timing (`timing.c/h`)

**Responsabilité** : Gestion des horaires d'exécution et calcul des prochaines occurrences.

**Structure de données** :
```c
typedef struct {
    uint64_t minutes;      // Bitmap 60 bits (0-59)
    uint32_t hours;        // Bitmap 24 bits (0-23)
    uint8_t daysofweek;    // Bitmap 7 bits (0-6, dimanche=0)
} timing_t;
```

**Algorithme de calcul de la prochaine exécution** :
```
calculate_next_execution(timing, from):
    Pour chaque jour J dans [0..7] :
        Si le bit du jour de la semaine est à 1 :
            Pour chaque heure H dans [0..23] :
                Si le bit de l'heure est à 1 :
                    Pour chaque minute M dans [0..59] :
                        Si le bit de la minute est à 1 :
                            Calculer timestamp = J + H:M
                            Si timestamp >= from :
                                Retourner timestamp
    Retourner -1 (pas de prochaine exécution)
```

**Optimisation** : L'algorithme s'arrête dès qu'il trouve la première occurrence valide. La recherche est limitée à 8 jours pour éviter les boucles infinies.

**Justification** : Cette représentation par bitmaps permet :
- Un stockage compact (13 octets seulement)
- Des vérifications rapides (opérations binaires)
- Une compatibilité avec le format crontab

#### 3. Module de tâches (`task.c/h`)

**Responsabilité** : Chargement, représentation et gestion des tâches depuis l'arborescence disque.

**Structures de données** :

```c
typedef struct cmd_t {
    uint16_t type;           // CMD_SIMPLE (0x5349) ou CMD_SEQUENCE (0x5351)
    
    // Pour CMD_SIMPLE :
    char **argv;
    int argc;
    
    // Pour CMD_SEQUENCE :
    struct cmd_t **subcmds;
    int nb_subcmds;
} cmd_t;

typedef struct {
    uint64_t taskid;
    cmd_t *cmd;
    timing_t timing;
    char task_dir[PATH_MAX];
    time_t next_execution;
} task_t;
```

**Algorithme de chargement récursif des commandes** :
```
read_cmd(cmd_dir):
    Lire cmd_dir/type → type
    
    Si type == CMD_SIMPLE :
        Lire cmd_dir/argv → arguments
        Retourner cmd_t{type, argv, argc}
    
    Sinon si type == CMD_SEQUENCE :
        Pour i = 0, 1, 2, ... tant que cmd_dir/i existe :
            subcmds[i] = read_cmd(cmd_dir/i)  // Récursion
        Retourner cmd_t{type, subcmds, nb_subcmds}
```

**Stratégie de gestion mémoire** :
- Allocation dynamique avec expansion par facteur 2 pour les tableaux
- Libération récursive via `free_cmd()` qui parcourt l'arborescence
- Utilisation de `calloc()` pour initialiser à NULL (détection des erreurs)

**Justification du choix récursif** :
- Simplicité du code (miroir de la structure disque)
- Support naturel des séquences imbriquées à profondeur arbitraire
- Facilite l'exécution qui est également récursive

#### 4. Module d'exécution (`execution.c/h`)

**Responsabilité** : Exécution des commandes et enregistrement des résultats.

**Algorithme pour commandes simples** :
```
execute_simple_cmd(cmd, stdout_path, stderr_path):
    pid = fork()
    
    Si pid == 0 (fils) :
        Ouvrir stdout_path en O_WRONLY|O_CREAT|O_TRUNC
        Ouvrir stderr_path en O_WRONLY|O_CREAT|O_TRUNC
        dup2(stdout_fd, STDOUT_FILENO)
        dup2(stderr_fd, STDERR_FILENO)
        execvp(cmd->argv[0], cmd->argv)
        exit(127)  // Erreur exec
    
    Sinon (père) :
        waitpid(pid, &status, 0)
        Retourner WEXITSTATUS(status)
```

**Algorithme pour séquences** :
```
execute_sequence(cmd, stdout_path, stderr_path):
    last_exitcode = 0
    
    Pour chaque subcmd dans cmd->subcmds :
        Si subcmd est CMD_SIMPLE :
            Exécuter avec sorties en mode O_APPEND
            last_exitcode = code de retour
        
        Sinon si subcmd est CMD_SEQUENCE :
            last_exitcode = execute_sequence(subcmd, ...)  // Récursion
    
    Retourner last_exitcode
```

**Stratégie de gestion des sorties** :
- Commande simple : mode TRUNC (écrase les fichiers)
- Séquence : mode APPEND pour chaque sous-commande (concaténation)
- Permet de voir la sortie complète de toutes les commandes d'une séquence

**Enregistrement des exécutions** :
```
log_execution(task_dir, timestamp, exitcode):
    Ouvrir task_dir/times-exitcodes en O_APPEND
    Écrire timestamp (int64 big-endian)
    Écrire exitcode (uint16 big-endian, 0xFFFF si erreur)
```

**Justification** :
- Séparation claire entre exécution et logging
- Gestion robuste des erreurs (code 0xFFFF)
- Préservation de l'historique complet

#### 5. Module de communication (`communication.c/h`)

**Responsabilité** : Gestion du protocole de communication via tubes nommés.

**Architecture des tubes** :
```
/tmp/$USER/erraid/pipes/
├── erraid-request-pipe   (client → démon)
└── erraid-reply-pipe     (démon → client)
```

**Protocole de communication** :

Chaque requête commence par un OPCODE (uint16) :
- `0x4c53` ('LS') : LIST
- `0x5458` ('TX') : TIMES_EXITCODES
- `0x534f` ('SO') : STDOUT
- `0x5345` ('SE') : STDERR
- `0x4b49` ('TM') : TERMINATE

Chaque réponse commence par un ANSTYPE (uint16) :
- `0x4f4b` ('OK') : succès
- `0x4552` ('ER') : erreur (suivi d'un ERRCODE)

**Stratégie de lecture des requêtes** :
```
read_request(fd, &opcode, &data):
    Lire opcode (uint16)
    
    Switch opcode :
        Cas LIST, TERMINATE :
            data = NULL
        
        Cas TIMES_EXITCODES, STDOUT, STDERR :
            Allouer et lire taskid (uint64)
            data = &taskid
        
        Défaut :
            Erreur opcode inconnu
```

**Stratégie d'écriture des réponses** :

Pour LIST, la réponse contient la structure complète des commandes :
```
write_reply_ok_list(fd, tasks, nb_tasks):
    Écrire ANSTYPE='OK'
    Écrire NBTASKS
    
    Pour chaque tâche :
        Écrire TASKID
        Écrire TIMING (13 octets)
        Écrire COMMAND (récursivement) :
            Écrire TYPE
            Si CMD_SIMPLE :
                Écrire ARGC
                Pour chaque argument :
                    Écrire STRING
            Si CMD_SEQUENCE :
                Écrire NBCMDS
                Pour chaque sous-commande :
                    Écrire COMMAND (récursion)
```

**Justification** :
- Tubes unidirectionnels : évite les deadlocks
- Lecture/écriture par blocs structurés : cohérence garantie
- Création des tubes par le démon : le client n'a pas besoin de privilèges

#### 6. Module démon (`erraid.c`)

**Responsabilité** : Orchestration de l'exécution et gestion des requêtes.

**Architecture de la boucle principale** :
```
main():
    Charger toutes les tâches depuis tasks/
    Créer les tubes de communication
    Ouvrir request_pipe en O_RDONLY|O_NONBLOCK
    
    Tant que !should_stop ET nb_tasks > 0 :
        next_task = find_next_task(tasks)
        wait_time = next_task->next_execution - now()
        
        // Multiplexage avec select
        FD_SET(request_fd)
        timeout = min(wait_time, 10 secondes)
        ret = select(request_fd+1, readfds, NULL, NULL, timeout)
        
        Si ret > 0 :  // Requête disponible
            Ouvrir reply_pipe en O_WRONLY
            handle_request(request_fd, reply_fd, tasks)
            Fermer reply_pipe
        
        Si now() >= next_task->next_execution :
            execute_task(next_task)
            next_task->next_execution = calculate_next_execution(...)
```

**Algorithme de recherche de la prochaine tâche** :
```
find_next_task(tasks, nb_tasks):
    next = NULL
    earliest = -1
    
    Pour chaque tâche :
        Si tâche->next_execution != -1 :
            Si earliest == -1 OU tâche->next_execution < earliest :
                earliest = tâche->next_execution
                next = tâche
    
    Retourner next
```

**Gestion des requêtes** :

Chaque type de requête a son handler :
- `handle_list()` : retourne la liste complète des tâches
- `handle_times_exitcodes()` : lit le fichier `times-exitcodes` et le renvoie
- `handle_output()` : lit `stdout` ou `stderr` et le renvoie
- Gestion des erreurs : NOT_FOUND, NOT_RUN

**Stratégie de multiplexage** :
- `select()` permet d'attendre soit une requête, soit un timeout
- Le timeout est limité à 10 secondes maximum pour éviter les blocages
- Le tube request est en mode non-bloquant pour éviter les deadlocks

**Justification** :
- Architecture événementielle simple sans threads
- Gestion propre de l'arrêt (signaux + requête TERMINATE)
- Pas de polling actif grâce à `select()`

#### 7. Module client (`tadmor.c`)

**Responsabilité** : Interface utilisateur et formatage des réponses.

**Architecture** :
```
main(argc, argv):
    Parser les options avec getopt()
    Ouvrir request_pipe en O_WRONLY
    Ouvrir reply_pipe en O_RDONLY
    
    Envoyer la requête appropriée
    Lire la réponse
    
    Si ANSTYPE == ERROR :
        Afficher l'erreur
    Sinon :
        Formater et afficher les données
    
    Fermer les tubes
```

**Reconstruction des commandlines** :

Pour afficher les commandes dans LIST, le client reconstruit une représentation textuelle :
```
build_commandline_from_cmd(cmd):
    Si cmd->type == CMD_SIMPLE :
        Retourner "arg0 arg1 arg2 ..."
    
    Sinon si cmd->type == CMD_SEQUENCE :
        result = ""
        Pour chaque subcmd :
            Si subcmd est une séquence :
                result += "( " + build_commandline_from_cmd(subcmd) + " )"
            Sinon :
                result += build_commandline_from_cmd(subcmd)
            
            Si pas dernière :
                result += " ; "
        Retourner result
```

**Formatage des sorties** :

Pour TIMES_EXITCODES :
```c
time_t t = execution.timestamp;
struct tm *tm = localtime(&t);
strftime(buffer, "%Y-%m-%d %H:%M:%S", tm);

if (exitcode == 0xFFFF)
    printf("%s error\n", buffer);
else
    printf("%s %u\n", buffer, exitcode);
```

**Justification** :
- Client léger : toute la logique métier est dans le démon
- Formatage pour humains : dates lisibles, parenthèses pour les séquences
- Gestion propre des erreurs avec messages explicites

### Stratégies transversales

#### Gestion de la mémoire

**Principe** : Allocation dynamique systématique avec libération explicite.

**Patterns utilisés** :
- Tableaux dynamiques avec capacité initiale et expansion par facteur 2
- Libération récursive pour les structures arborescentes
- Utilisation de `calloc()` pour initialiser à NULL (facilite la détection d'erreurs)

**Exemple pour les tâches** :
```c
// Allocation
int capacity = 16;
tasks = malloc(capacity * sizeof(task_t*));

// Expansion
if (nb_tasks >= capacity) {
    capacity *= 2;
    tasks = realloc(tasks, capacity * sizeof(task_t*));
}

// Libération
for (int i = 0; i < nb_tasks; i++) {
    free_task(tasks[i]);  // Libère récursivement cmd, argv, etc.
}
free(tasks);
```

#### Gestion des erreurs

**Stratégie** : Vérification systématique des valeurs de retour et propagation des erreurs.

**Pattern utilisé** :
```c
if (fonction_critique() < 0) {
    perror("fonction_critique");
    // Libération des ressources déjà allouées
    goto error;
}

// Code normal...

return 0;

error:
    // Nettoyage
    return -1;
```

**Codes d'erreur du protocole** :
- `0x4e46` ('NF') : tâche non trouvée
- `0x4e52` ('NR') : tâche non encore exécutée

#### Portabilité

**Choix de design** :
- Utilisation exclusive d'appels POSIX standards
- Sérialisation en big-endian pour indépendance de l'architecture
- Pas de dépendance à des bibliothèques externes

**Fonctions système utilisées** :
- Fichiers : `open()`, `read()`, `write()`, `close()`, `stat()`, `mkdir()`
- Tubes : `mkfifo()`
- Processus : `fork()`, `execvp()`, `waitpid()`
- Synchronisation : `select()`
- Signaux : `signal()`

### Choix d'implémentation détaillés

#### Pourquoi deux tubes unidirectionnels plutôt qu'un bidirectionnel ?

**Décision** : Utiliser deux tubes nommés séparés (request et reply) plutôt qu'un seul tube bidirectionnel.

**Justification** :
1. **Simplicité de synchronisation** : Pas de risque de confusion entre requête et réponse
2. **Clarté du code** : Chaque tube a un rôle bien défini (lecture ou écriture)
3. **Évite les deadlocks** : Le client écrit dans request et lit dans reply, le démon fait l'inverse
4. **Standard POSIX** : Les tubes nommés sont naturellement unidirectionnels

#### Pourquoi select() plutôt que des threads ?

**Décision** : Utiliser `select()` dans une boucle événementielle plutôt que plusieurs threads.

**Justification** :
1. **Simplicité** : Pas besoin de mutex, sémaphores ou synchronisation inter-threads
2. **Performance** : Pour ce cas d'usage (mono-client), les threads n'apportent rien
3. **Déterminisme** : Le comportement est prévisible et facile à déboguer
4. **Portabilité** : `select()` est plus portable que les threads POSIX

#### Pourquoi une structure récursive pour les commandes ?

**Décision** : Représenter les commandes avec une structure récursive `cmd_t` contenant des pointeurs vers des sous-commandes.

**Justification** :
1. **Miroir de la structure disque** : L'arborescence mémoire reflète l'arborescence fichiers
2. **Extensibilité** : Facile d'ajouter de nouveaux types (pipelines, conditionnelles)
3. **Algorithmes naturels** : Le chargement et l'exécution sont récursifs par nature
4. **Profondeur arbitraire** : Support des séquences imbriquées sans limite

#### Pourquoi recalculer next_execution après chaque exécution ?

**Décision** : Recalculer la prochaine date d'exécution immédiatement après chaque exécution de tâche.

**Justification** :
1. **Exactitude** : Garantit que la tâche est toujours planifiée pour le bon moment
2. **Robustesse** : Gère les retards d'exécution (si une tâche prend du temps)
3. **Simplicité** : Pas besoin de maintenir une file d'attente complexe
4. **Prévisibilité** : Le comportement est identique à cron

#### Pourquoi stocker les commandes complètes dans les réponses LIST ?

**Décision** : Envoyer la structure complète des commandes (avec tous les sous-niveaux) dans la réponse LIST plutôt qu'une simple chaîne.

**Justification** :
1. **Cohérence du protocole** : Toutes les données sont envoyées en format binaire structuré
2. **Reconstruction fidèle** : Le client peut reconstruire exactement la commandline avec les parenthèses
3. **Extensibilité** : Permet au client de faire des opérations plus avancées sur les commandes
4. **Respect des spécifications** : Le protocole demande explicitement cette structure

### Diagrammes de flux

#### Flux de démarrage du démon

```
[Démarrage]
    ↓
[Parser les options -r]
    ↓
[Créer/vérifier run_dir/]
    ↓
[Vérifier run_dir/tasks/]
    ↓
[Créer run_dir/pipes/]
    ↓
[Créer les tubes nommés]
    ↓
[Installer les gestionnaires de signaux]
    ↓
[Charger toutes les tâches depuis tasks/]
    ↓
[Pour chaque tâche : calculer next_execution]
    ↓
[Afficher la liste des tâches]
    ↓
[Ouvrir request_pipe en O_NONBLOCK]
    ↓
[Entrer dans la boucle principale]
```

#### Flux de la boucle principale du démon

```
[Boucle : while (!should_stop && nb_tasks > 0)]
    ↓
[Trouver la tâche avec next_execution le plus proche]
    ↓
[Calculer wait_time = next_execution - now]
    ↓
[Préparer select() avec timeout = min(wait_time, 10s)]
    ↓
[Appeler select()]
    ↓
    ├─ [Timeout] ──────────────────────┐
    │                                   ↓
    │                        [Vérifier si tâche à exécuter]
    │                                   ↓
    │                        [now >= next_execution ?]
    │                                   ↓
    │                        [OUI : execute_task()]
    │                                   ↓
    │                        [Recalculer next_execution]
    │                                   ↓
    └───────────────────────────────────┘
    │
    ├─ [Requête disponible] ───────────┐
    │                                   ↓
    │                        [Ouvrir reply_pipe]
    │                                   ↓
    │                        [handle_request()]
    │                                   ↓
    │                        [Fermer reply_pipe]
    │                                   ↓
    └───────────────────────────────────┘
    │
    └─ [Erreur ou signal] ──> [should_stop = 1]
```

#### Flux d'une requête client

```
[Client : tadmor -l]
    ↓
[Parser les options]
    ↓
[Ouvrir request_pipe en O_WRONLY]
    ↓
[Ouvrir reply_pipe en O_RDONLY]
    ↓
[Écrire OPCODE='LS']
    ↓
[Attendre sur read(reply_pipe)]
    ↓
[Démon détecte la requête via select()]
    ↓
[Démon lit OPCODE]
    ↓
[Démon ouvre reply_pipe]
    ↓
[Démon appelle handle_list()]
    ↓
[Démon écrit ANSTYPE='OK' + données]
    ↓
[Démon ferme reply_pipe]
    ↓
[Client reçoit la réponse]
    ↓
[Client lit ANSTYPE]
    ↓
[Client lit les données (NBTASKS + tasks[])]
    ↓
[Client formate et affiche]
    ↓
[Client ferme les tubes]
    ↓
[Client termine]
```

### Limites et perspectives d'amélioration

#### Limites actuelles

1. **Mono-utilisateur** : Un seul client peut communiquer à la fois
   - Cause : Utilisation de tubes nommés partagés
   - Impact : Deux clients simultanés peuvent mélanger leurs requêtes/réponses

2. **Pas de verrouillage** : Les fichiers ne sont pas verrouillés pendant les écritures
   - Cause : Simplification pour le projet
   - Impact : Corruption possible si deux processus modifient simultanément

3. **Gestion de la concurrence** : Le démon ne peut traiter qu'une requête à la fois
   - Cause : Architecture à boucle unique
   - Impact : Une requête longue bloque les autres

4. **Types de commandes** : Seules les commandes simples et séquences sont supportées
   - Cause : Limité au jalon 2
   - Impact : Pas de pipelines ni de conditionnelles

5. **Recherche linéaire** : La prochaine tâche est trouvée par parcours complet
   - Cause : Simplicité d'implémentation
   - Impact : O(n) à chaque itération, problématique pour beaucoup de tâches

#### Améliorations possibles

##### 1. Support multi-clients avec tubes anonymes

**Principe** : Chaque client crée un tube anonyme pour sa réponse.

```c
// Client
int reply_pipe[2];
pipe(reply_pipe);

// Envoyer le PID dans la requête
write(request_fd, &getpid(), sizeof(pid_t));

// Créer un tube nommé temporaire : /tmp/erraid-reply-PID
sprintf(temp_pipe, "/tmp/erraid-reply-%d", getpid());
mkfifo(temp_pipe, 0600);

// Attendre la réponse sur ce tube
```

##### 2. Verrouillage des fichiers avec flock

```c
int fd = open(path, O_WRONLY);
flock(fd, LOCK_EX);  // Verrou exclusif
// Écriture sécurisée
flock(fd, LOCK_UN);
close(fd);
```

##### 3. Support des pipelines

**Structure étendue** :
```c
typedef struct {
    uint16_t type;  // CMD_SIMPLE, CMD_SEQUENCE, CMD_PIPELINE
    
    union {
        // Pour CMD_PIPELINE
        struct {
            cmd_t **pipeline_cmds;
            int nb_pipeline_cmds;
        };
    };
} cmd_t;
```

**Algorithme d'exécution** :
```c
execute_pipeline(cmds, n):
    Pour i = 0 à n-1 :
        Si i < n-1 :
            pipe(pipefd)
        
        fork()
        
        Si fils :
            Si i > 0 : dup2(prev_read, STDIN)
            Si i < n-1 : dup2(pipefd[1], STDOUT)
            execvp(cmds[i])
        
        Si père :
            Si i > 0 : close(prev_read)
            prev_read = pipefd[0]
            close(pipefd[1])
```

##### 4. Optimisation avec heap pour les tâches

**Structure** : File de priorité (min-heap) basée sur `next_execution`

**Avantages** :
- Trouver la prochaine tâche : O(1) au lieu de O(n)
- Mise à jour après exécution : O(log n)

**Implémentation** :
```c
typedef struct {
    task_t **tasks;
    int size;
    int capacity;
} task_heap_t;

task_t* heap_peek_min(task_heap_t *heap) {
    return heap->tasks[0];  // O(1)
}

void heap_update(task_heap_t *heap, task_t *task) {
    // Trouver la tâche et faire bubble-down/bubble-up : O(log n)
}
```

##### 5. Journalisation structurée

**Principe** : Tous les événements sont loggés dans un fichier central.

```c
void log_event(const char *level, const char *fmt, ...) {
    FILE *log = fopen("/tmp/erraid/erraid.log", "a");
    time_t now = time(NULL);
    fprintf(log, "[%s] %s: ", ctime(&now), level);
    // Formater le message
    fclose(log);
}

// Utilisation
log_event("INFO", "Task %lu executed with exit code %d", taskid, exitcode);
log_event("ERROR", "Failed to open file %s: %s", path, strerror(errno));
```

##### 6. Limitation de la taille des fichiers de sortie

**Problème** : Une tâche qui écrit beaucoup peut remplir le disque.

**Solution** : Limiter à 1 Mo par exemple.

```c
// Avant l'exécution
struct rlimit limit;
limit.rlim_cur = 1024 * 1024;  // 1 Mo
limit.rlim_max = 1024 * 1024;
setrlimit(RLIMIT_FSIZE, &limit);

// Ou tronquer après coup
void truncate_output(const char *path, size_t max_size) {
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > max_size) {
        // Garder seulement les dernières max_size octets
        truncate(path, max_size);
    }
}
```

### Mesures de performance

#### Complexité des opérations principales

| Opération | Complexité temporelle | Complexité spatiale |
|-----------|----------------------|---------------------|
| Chargement des tâches | O(n × d) | O(n × d) |
| Recherche prochaine tâche | O(n) | O(1) |
| Exécution tâche simple | O(1) | O(1) |
| Exécution séquence | O(m) | O(d) |
| Requête LIST | O(n × (d + a)) | O(n × (d + a)) |
| Requête TIMES_EXITCODES | O(e) | O(e) |
| Requête STDOUT/STDERR | O(s) | O(s) |

Légende :
- n = nombre de tâches
- d = profondeur maximale des séquences imbriquées
- m = nombre de sous-commandes dans la séquence
- a = longueur moyenne des commandlines
- e = nombre d'exécutions d'une tâche
- s = taille de la sortie (stdout/stderr)

#### Consommation mémoire estimée

Pour 100 tâches avec des commandes moyennes :
- Tâches : 100 × 200 octets = 20 Ko
- Commandes : 100 × 500 octets = 50 Ko
- Total : ~70 Ko (négligeable)

### Tests et validation

#### Tests fonctionnels réalisables

1. **Test du chargement** :
```bash
# Créer une arborescence de test
# Lancer le démon
# Vérifier que toutes les tâches sont affichées
```

2. **Test d'exécution** :
```bash
# Créer une tâche qui s'exécute chaque minute
# Attendre 3 minutes
# Vérifier avec -x que 3 exécutions sont enregistrées
```

3. **Test des séquences** :
```bash
# Créer une séquence de 3 commandes
# Vérifier avec -o que toutes les sorties sont concaténées
```

4. **Test des erreurs** :
```bash
# Demander une tâche inexistante
# Vérifier le code d'erreur NOT_FOUND
```

5. **Test de terminaison** :
```bash
# Lancer le démon
# Envoyer -q
# Vérifier que le processus se termine
```

#### Validation du protocole

```bash
# Capturer les échanges avec strace
strace -e trace=read,write -s 1000 ./tadmor -l

# Vérifier avec hexdump
./tadmor -l | hexdump -C
```

### Conclusion

L'architecture adoptée privilégie :

1. **Simplicité** : Code lisible, structures directes, pas de sur-ingénierie
2. **Modularité** : Chaque module a une responsabilité unique et bien définie
3. **Robustesse** : Gestion systématique des erreurs, libération de la mémoire
4. **Maintenabilité** : Code bien structuré, facile à étendre
5. **Conformité** : Respect strict des spécifications POSIX et du protocole

Cette approche permet de répondre aux exigences du projet tout en gardant une base de code compréhensible et évolutive. Les limitations actuelles sont assumées et les voies d'amélioration sont identifiées pour d'éventuelles extensions futures.

### Auteurs

- BENAMARA Abderrahmane
- PALMA Michele
- SOULE Makine