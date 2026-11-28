# Laboratoire Windows de SHIELD Theme Maker

Le laboratoire compile les mêmes modules C que l'application pour le cadrage, le corps des thèmes, le rendu des splashes, les ZIP, le décodage MP3/Vorbis et la conversion BCSTM. L'interface, les services de la console et la sortie sonore NDSP restent propres à la 3DS.

## Compiler et lancer

Installez Git, Zig, Python 3 et FFmpeg pour Windows. Depuis le dossier du projet, lancez les commandes suivantes dans PowerShell. Les dépendances C de Tremor et libogg sont récupérées à des révisions précises.

```powershell
.\tools\windows_lab\build.ps1 -Zig zig
python tools/windows_lab/regression.py --lab build/windows-lab/shield-theme-lab.exe --ffmpeg C:/outils/ffmpeg.exe --out build/windows-lab/results
```

Le script crée des images et des pistes audio synthétiques. Le rapport `comparison.html` contient l'image originale, les anciens et nouveaux cadrages, les aperçus de splash, les courbes audio et des lecteurs à déclencher à la main. `metrics.json` contient les mesures brutes. Les temps mesurent le traitement natif Windows, et la mémoire est le pic de mémoire résidente de l'ensemble du processus. Les mesures varient selon la machine.

Pour comparer un clip de votre choix, ajoutez `--audio <fichier> --start-ms 20000 --end-ms 30000`. Pour isoler un réglage, le binaire accepte aussi les commandes suivantes.

```text
crop IMAGE SORTIE W H MODE ZOOM X Y manual|auto|legacy
splash IMAGE_HAUT IMAGE_BAS DOSSIER_DE_TRAVAIL ZIP
probe SOURCE_AUDIO
bcstm FICHIER_BCSTM
convert SOURCE BCSTM DEBUT_MS FIN_MS FONDU_MS AUTO QUALITE LEGACY [VITESSE [ANNULATION]]
limits
```

Pour `convert`, `AUTO` et `LEGACY` valent 0 ou 1, et `QUALITE` va de 0 à 6. `VITESSE` vaut 1000 par défaut et représente le multiplicateur en millièmes. Pour `crop`, les modes 0, 1 et 2 correspondent à Remplir, Entière et Prolonger. Le dossier de travail de `splash` doit exister.

## Mesures de la version de test 0.3.0

- Le sujet de l'image asymétrique occupe 7 649 pixels identifiés dans le nouveau cadrage, contre 6 347 dans l'ancien cadrage, sur cette mire.
- La conversion d'un passage de 10 s à partir de la 195e seconde d'un MP3 VBR a pris environ 34 ms sur Windows, contre 191 ms dans le mode de référence. Le passage conservé est de 9,968 s contre 9,472 s.
- Le test d'aliasing convertit une sinusoïde de 12 kHz en 16 kHz. Le RMS du signal résiduel est passé de 12 811 à 95 sur l'échelle PCM16.
- À partir d'une source MP3 de 8 401 964 octets, une conversion atteint exactement 3 371 008 octets sans dépasser la limite. Les tests ont aussi couvert les MP3 128, 256 et 320 kb/s, le VBR sans Xing et un échantillon synthétique free-format 384 kb/s.
- Une piste de 400 Hz ressort à 100 Hz à 0,25×, environ 410 Hz à 1,025× et 800 Hz à 2×. La durée varie dans la même proportion.

## Vérification sur console

Le test supplémentaire `themezer_smoke.cpp` utilise le lecteur ZIP et le code d'installation de Themezer-3DS avec son système de fichiers de test en mémoire. Il a repéré les deux ZIP de test dans /Splashes, lu leurs métadonnées et retrouvé chaque fichier sous /luma après installation simulée. Le Python compare aussi chaque pixel du PNG avec les fichiers lus par Luma. La structure de l'archive a été comparée aux noms de fichiers lus par Anemone3DS.

Sur Old 3DS et 2DS, il reste à vérifier la navigation réelle, le temps de traitement SD, la préécoute NDSP, ainsi que l'apparition, la prévisualisation et l'installation du ZIP dans les deux gestionnaires. Le laboratoire laisse l'écoute des comparaisons à l'utilisateur dans le rapport HTML.
