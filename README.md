# Flipper-SSTV

Application pour Flipper Zero qui encode une image en SSTV (mode **Robot36**) et l'émet en FM avec la radio interne (CC1101), sans module externe.

## Fonctions

- Image BMP 320x240 (24 ou 32 bits, non compressée) choisie sur la carte SD, ou mire de test intégrée
- Fréquences : 433.400, 434.000 et 434.500 MHz
- Puissance (réglage nominal) : -30, -20 ou -10 dBm
- Une image dure environ 37 secondes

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

## Préparer une image

Avec ImageMagick :

```bash
convert photo.jpg -resize 320x240^ -gravity center -extent 320x240 -type TrueColor BMP3:image.bmp
```

Copier ensuite `image.bmp` sur la carte SD du Flipper.

## Utilisation

| Touche | Action |
| --- | --- |
| Haut / Bas | Changer de ligne |
| Gauche / Droite | Changer la fréquence ou la puissance ; sur la ligne Image, revenir à la mire |
| OK | Choisir une image, ou émettre |
| Retour | Arrêter l'émission, ou quitter |

Pour recevoir : un récepteur réglé en FM étroite (NFM) sur la même fréquence, et un décodeur SSTV en mode Robot36 ou automatique.

## Structure du code

- `sstv.c`, `sstv.h` : encodeur Robot36, sans dépendance au Flipper
- `sstv_tx.c` : interface, lecture du BMP et émission radio
- `application.fam` : manifeste de l'application

## Réglementation

L'émission radio est réglementée. Vérifiez que la fréquence, la puissance et le type d'émission sont autorisés dans votre pays, et si une licence radioamateur est nécessaire.
