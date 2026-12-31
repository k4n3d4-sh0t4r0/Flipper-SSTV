# Flipper-SSTV

Application pour Flipper Zero qui encode une image en SSTV (modes **Robot36**, **Martin**, **Scottie** et **PD**) et l'émet en FM avec la radio interne (CC1101), sans module externe.

## Fonctions

- Image PNG, JPEG ou BMP de n'importe quelle taille choisie sur la carte SD et convertie automatiquement, ou mire de test intégrée
- Fréquence au choix, réglable au kHz près, avec trois préréglages : 433.400, 434.000 et 434.500 MHz
- Puissance (réglage nominal) : -30, -20 ou -10 dBm
- Sept modes :

| Mode | Image | Durée |
| --- | --- | --- |
| Robot36 | 320x240 | 37 s |
| Martin M1 | 320x256 | 115 s |
| Martin M2 | 320x256 | 59 s |
| Scottie S1 | 320x256 | 111 s |
| Scottie S2 | 320x256 | 72 s |
| PD90 | 320x256 | 91 s |
| PD120 | 640x496 | 127 s |

PD120 a la meilleure définition, Robot36 est le plus rapide.

## Compilation et installation

Avec [ufbt](https://github.com/flipperdevices/flipperzero-ufbt) :

```bash
pip install ufbt
```

### SDK Momentum

L'application est compatible avec le firmware [Momentum](https://github.com/Next-Flip/Momentum-Firmware) (compilation vérifiée avec `mntm-012`). Télécharger `flipper-z-f7-sdk-mntm-012.zip` depuis la page [mntm-012](https://github.com/Next-Flip/Momentum-Firmware/releases/tag/mntm-012), puis :

```bash
ufbt update --local flipper-z-f7-sdk-mntm-012.zip --hw-target f7
```

Prendre le SDK de la version installée sur le Flipper. Sans cette étape, ufbt utilise le SDK du firmware officiel (compilation vérifiée avec la version 1.5.1).

### Compiler et installer

Compiler (le fichier `.fap` est créé dans `dist/`) :

```bash
ufbt
```

Installer et lancer sur le Flipper branché en USB :

```bash
ufbt launch
```

Sans ufbt, copier `sstv_tx.fap` dans `apps/Sub-GHz/` sur la carte SD.

L'application apparaît ensuite dans `Apps > Sub-GHz > SSTV TX`.

## Images

Copier l'image sur la carte SD du Flipper, puis la choisir dans l'application. Elle est convertie à la taille du mode juste avant l'émission. L'image est affichée en entier, avec des bandes noires si ses proportions ne sont pas celles du mode.

| Format | Limites |
| --- | --- |
| PNG | Pas de PNG entrelacé. Les zones transparentes deviennent blanches. |
| JPEG | Pas de JPEG progressif ni CMJN. |
| BMP | 24 ou 32 bits, non compressé. |

- La taille maximale est de 16384 pixels de côté, dans la limite de la mémoire libre.
- Plus l'image est grande, plus la conversion est longue. Retour l'annule.
- L'orientation enregistrée par les téléphones (EXIF) est ignorée : une photo peut apparaître tournée.

Pour une image refusée, trop lente ou tournée, la préparer sur ordinateur avec ImageMagick (640x496 convient à tous les modes) :

```bash
convert photo.jpg -auto-orient -resize 640x496 image.png
```

## Utilisation

| Touche | Action |
| --- | --- |
| Haut / Bas | Changer de ligne |
| Gauche / Droite | Changer le mode, la fréquence ou la puissance ; sur la ligne Image, revenir à la mire |
| OK | Choisir une image, saisir une fréquence, ou émettre |
| Retour | Arrêter l'émission, ou quitter |

Pour recevoir : un récepteur réglé en FM étroite (NFM) sur la même fréquence, et un décodeur SSTV réglé sur le même mode ou en automatique.

### Choisir une fréquence

Sur la ligne Freq, appuyer sur OK. Gauche et Droite changent de chiffre, Haut et Bas le modifient, OK valide et Retour annule. L'écran indique en direct si l'émission est possible.

| Bande | Firmware officiel | Momentum, par défaut |
| --- | --- | --- |
| 300 MHz | 300 à 348 MHz | 300 à 350 MHz |
| 400 MHz | 387 à 464 MHz | 387 à 467.75 MHz |
| 800-900 MHz | 779 à 928 MHz | 779 à 928 MHz |

Ce sont les limites du matériel et du firmware. Le firmware bloque aussi les fréquences interdites dans la région du Flipper, et l'application respecte ce blocage.

## Structure du code

- `sstv.c`, `sstv.h` : encodeur SSTV, sans dépendance au Flipper
- `convert.c`, `convert.h` : lecture des images PNG, JPEG et BMP et mise à la taille, sans dépendance au Flipper
- `picojpeg/` : décodeur JPEG [picojpeg](https://github.com/richgel999/picojpeg) de Rich Geldreich (domaine public)
- `sstv_tx.c` : interface et émission radio
- `application.fam` : manifeste de l'application

## Réglementation

L'émission radio est réglementée. Le fait que l'application accepte une fréquence ne veut pas dire que son usage est autorisé : beaucoup de ces fréquences sont réservées à d'autres services (secours, aviation, téléphonie). En particulier, ne jamais émettre entre 406.0 et 406.1 MHz, réservé aux balises de détresse. Vérifiez que la fréquence, la puissance et le type d'émission sont autorisés dans votre pays, et si une licence radioamateur est nécessaire.
