# Mode d'emploi - erraid/tadmor

### Description générale

Ce projet implémente un système de planification de tâches composé de deux programmes :
- **erraid** : démon qui exécute automatiquement les tâches planifiées
- **tadmor** : client permettant d'interagir avec le démon

### Prérequis

- Système Linux (testé sur Ubuntu 24)
- Compilateur GCC
- Make

### Installation et compilation

```bash
# Cloner ou extraire le projet
cd projet-sys5-2025/

# Compiler
make

# Nettoyer les fichiers objets
make clean

# Nettoyer complètement (supprimer les exécutables)
make distclean
```

Après compilation, deux exécutables sont créés à la racine : `erraid` et `tadmor`.

### Utilisation du démon (erraid)

#### Démarrage

```bash
./erraid [-r RUN_DIRECTORY]
```

**Options :**
- `-r RUN_DIRECTORY` : spécifie le répertoire de stockage des tâches
  - Défaut : `/tmp/$USER/erraid`
  - Doit contenir un sous-répertoire `tasks/` avec les tâches à exécuter
- `-h` : affiche l'aide

**Important :** Le démon doit être lancé depuis un terminal ou en arrière-plan :

```bash
# Lancement en arrière-plan
./erraid &

# Ou avec un répertoire personnalisé
./erraid -r /chemin/vers/mon/repertoire &
```

#### Comportement

Au démarrage, le démon :
1. Crée le répertoire `pipes/` pour la communication s'il n'existe pas
2. Charge toutes les tâches depuis le répertoire `tasks/`
3. Calcule les prochaines dates d'exécution pour chaque tâche
4. Affiche la liste des tâches chargées avec leurs horaires

Ensuite, il :
- Attend les requêtes du client via les tubes nommés
- Exécute les tâches aux moments prévus
- Enregistre les résultats d'exécution (codes de retour, stdout, stderr)

#### Arrêt

Le démon peut être arrêté de trois façons :
- Commande client : `./tadmor -q`
- Signal : `Ctrl+C` ou `kill` (SIGINT/SIGTERM)
- Automatiquement lorsqu'il n'y a plus de tâches à exécuter

### Utilisation du client (tadmor)

#### Synopsis

```bash
./tadmor [OPTIONS]
```

#### Options disponibles

##### Consultation des tâches

```bash
# Lister toutes les tâches
./tadmor -l
```

Affiche chaque tâche au format :
```
TASKID: MINUTES HOURS DAYSOFWEEK COMMANDLINE
```

Exemple de sortie :
```
81: * * * echo coucou
82: 0,3,6,9 * * date
84: * * * (echo coucou; date; echo au revoir)
```

##### Consultation de l'historique d'exécution

```bash
# Historique des exécutions d'une tâche
./tadmor -x TASKID
```

Affiche pour chaque exécution :
- La date et l'heure au format `YYYY-MM-DD HH:MM:SS`
- Le code de retour (0-255) ou `error` si anomalie

Exemple de sortie :
```
2025-10-21 17:59:00 0
2025-10-21 18:00:00 0
2025-10-21 18:01:00 0
```

##### Consultation des sorties

```bash
# Sortie standard de la dernière exécution
./tadmor -o TASKID

# Sortie d'erreur de la dernière exécution
./tadmor -e TASKID
```

Affiche le contenu complet du fichier stdout ou stderr de la dernière exécution.

##### Arrêt du démon

```bash
# Terminer proprement le démon
./tadmor -q
```

##### Options générales

```bash
# Spécifier le répertoire des tubes de communication
./tadmor -p PIPES_DIR

# Afficher l'aide
./tadmor -h
```

Le répertoire par défaut est `/tmp/$USER/erraid/pipes`.

### Exemples d'utilisation complète

#### Exemple 1 : Consultation basique

```bash
# Démarrer le démon
./erraid &

# Attendre quelques secondes que le démon démarre
sleep 2

# Lister les tâches
./tadmor -l

# Consulter l'historique d'une tâche spécifique
./tadmor -x 81

# Voir la sortie de la dernière exécution
./tadmor -o 81

# Arrêter le démon
./tadmor -q
```

#### Exemple 2 : Utilisation avec un répertoire personnalisé

```bash
# Créer un répertoire de travail
mkdir -p ~/mon_erraid/tasks

# Copier une arborescence de tâches existante
cp -r /chemin/vers/tasks/* ~/mon_erraid/tasks/

# Démarrer le démon avec ce répertoire
./erraid -r ~/mon_erraid &

# Le client doit utiliser le même répertoire
./tadmor -p ~/mon_erraid/pipes -l

# Arrêt
./tadmor -p ~/mon_erraid/pipes -q
```

#### Exemple 3 : Surveillance d'une tâche

```bash
# Démarrer le démon
./erraid &

# Afficher l'historique toutes les 30 secondes
watch -n 30 './tadmor -x 82'

# Dans un autre terminal, voir les sorties en temps réel
while true; do
  clear
  ./tadmor -o 82
  sleep 10
done
```

### Gestion des erreurs

#### Erreurs courantes

**"Error: tasks directory not found"**
- Le répertoire `tasks/` n'existe pas dans le répertoire de stockage
- Solution : créer le répertoire ou spécifier le bon chemin avec `-r`

**"Is the daemon running?"**
- Le démon n'est pas démarré ou les tubes de communication sont inaccessibles
- Solution : vérifier que le démon tourne avec `ps aux | grep erraid`

**"Error: task XXXXX not found"**
- L'identifiant de tâche spécifié n'existe pas
- Solution : vérifier avec `./tadmor -l` les identifiants disponibles

**"Error: task XXXXX has not been executed yet"**
- La tâche n'a pas encore été exécutée (aucun historique disponible)
- Solution : attendre la première exécution

### Format de l'arborescence des tâches

Le démon lit les tâches depuis le répertoire `tasks/` qui doit respecter la structure suivante :

```
tasks/
└── [TASKID]/              # Répertoire nommé par l'identifiant unique
    ├── cmd/               # Description de la commande
    │   ├── type           # Type : 0x5349 (simple) ou 0x5351 (séquence)
    │   └── argv           # Arguments (si commande simple)
    │       ou
    │   ├── 0/, 1/, 2/...  # Sous-commandes (si séquence)
    ├── timing             # Horaires d'exécution (13 octets)
    ├── times-exitcodes    # Log des exécutions (créé automatiquement)
    ├── stdout             # Sortie standard (créé automatiquement)
    └── stderr             # Sortie d'erreur (créé automatiquement)
```

Les fichiers doivent être au format binaire big-endian selon les spécifications du projet.

### Notes importantes

1. **Mono-utilisateur** : Le système ne gère qu'un seul utilisateur à la fois
2. **Requêtes séquentielles** : Un seul client peut communiquer avec le démon à la fois
3. **Persistance** : Les résultats d'exécution sont sauvegardés sur disque et persistent après redémarrage
4. **Tâches abstraites** : Les tâches avec timing `- - -` ne sont jamais exécutées automatiquement

### Dépannage

Pour déboguer les problèmes de communication :

```bash
# Vérifier que les tubes existent
ls -l /tmp/$USER/erraid/pipes/

# Vérifier les permissions
ls -la /tmp/$USER/erraid/

# Voir les logs du démon (si lancé en premier plan)
./erraid -r /tmp/$USER/erraid

# Tester avec strace
strace -e trace=open,read,write ./tadmor -l
```

### Auteurs

- BENAMARA Abderrahmane
- PALMA Michele
- SOULE Makine