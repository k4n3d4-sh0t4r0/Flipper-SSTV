# Flipper-SSTV

Application pour Flipper Zero qui encode une image en SSTV (modes **Robot36**, **Martin**, **Scottie** et **PD**) et l'émet en FM avec la radio interne (CC1101), sans module externe.

## Fonctions

- Image BMP 320x240, 320x256, 640x480 ou 640x496 (24 ou 32 bits, non compressée) choisie sur la carte SD, ou mire de test intégrée
- Fréquences : 433.400, 434.000 et 434.500 MHz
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

## Préparer une image

Avec ImageMagick :

```bash
convert photo.jpg -resize 320x240^ -gravity center -extent 320x240 -type TrueColor BMP3:image.bmp
```

Copier ensuite `image.bmp` sur la carte SD du Flipper.

La commande ci-dessus convient à tous les modes. L'application double ou réduit de moitié les images si leur largeur n'est pas celle du mode, puis les centre : il peut rester une fine bande noire en haut et en bas, ou quelques lignes peuvent être coupées. Pour remplir exactement l'image, remplacer `320x240` (aux deux endroits) par la taille du mode, indiquée dans le tableau. C'est surtout utile en PD120, où une image 320x240 paraît moins nette.

## Utilisation

| Touche | Action |
| --- | --- |
| Haut / Bas | Changer de ligne |
| Gauche / Droite | Changer le mode, la fréquence ou la puissance ; sur la ligne Image, revenir à la mire |
| OK | Choisir une image, ou émettre |
| Retour | Arrêter l'émission, ou quitter |

Pour recevoir : un récepteur réglé en FM étroite (NFM) sur la même fréquence, et un décodeur SSTV réglé sur le même mode ou en automatique.

## Structure du code

- `sstv.c`, `sstv.h` : encodeur SSTV, sans dépendance au Flipper
- `sstv_tx.c` : interface, lecture du BMP et émission radio
- `application.fam` : manifeste de l'application

## Réglementation

L'émission radio est réglementée. Vérifiez que la fréquence, la puissance et le type d'émission sont autorisés dans votre pays, et si une licence radioamateur est nécessaire.
