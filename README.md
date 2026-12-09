# Killcam

Grabador de clips para Windows, liviano y local: guarda los últimos segundos del juego con una tecla, sin perder FPS, sin cuentas y sin servidores.

- Graba con el codificador de la placa (NVENC, AMF o el de Windows), así el juego casi no lo siente.
- Estudio tipo OBS: qué se graba, imágenes y textos encima y cada sonido en su propia pista (juego, Discord, micrófono, auriculares).
- Clips: favoritos, selección de varios, ordenar y filtrar, recortar y copiar para pegar en Discord.
- Blur hecho en la placa de video, a 30, 60 o 120 fps. Está inspirado en [f0e/blur](https://github.com/f0e/blur), pero no usa su código.
- Se actualiza solo desde los Releases de este repositorio.

## Descargar

Bajá `Killcam.exe` de la última versión en **[Releases](https://github.com/Ivoo120/killcam/releases/latest)**, ponelo en una carpeta y abrilo. Como el programa no tiene firma digital, puede que Windows te avise: tocá "Más información" y después "Ejecutar de todas formas".

## Compilar

Se compila desde Linux con MinGW-w64 y FFmpeg. Los pasos están en `LEEME-CODIGO.txt`.

## Licencias

Usa FFmpeg (LGPL 2.1) y la tipografía Outfit (SIL OFL 1.1). Los textos de las licencias están en `licencias/`.
