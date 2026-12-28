<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/branding/wordmark/svg/regular-dark.svg">
  <img src="assets/branding/wordmark/svg/regular-light.svg" alt="chrono." height="72">
</picture>

# Chrono · UMA Applications

[English](README.md)

Visor de imágenes y reproductor de video para Windows, escrito en C++ nativo. Cada foto o video flota sobre el escritorio, que se sigue viendo detrás de un oscurecimiento, y una biblioteca junta recientes, favoritos, álbumes y carpetas. Es un tributo al visor de fotos de Picasa 3. La interfaz viene en inglés y en español, y funciona sin cuentas ni conexión.

Es un solo ejecutable: no necesita instalar ningún componente aparte.

## Qué incluye

- Visor flotante sobre el escritorio, con zoom hacia el cursor, paneo con inercia, giros, presentación, pantalla completa y un modo concentrado sobre negro. La barra de burbujas de vidrio se esconde sola.
- Fotos JPG, JPEG, JFIF, PNG, WebP, GIF, BMP, TIFF, AVIF y SVG. Las fotos gigantes (más de 134 megapíxeles) se muestran por partes, a medida que se las mira.
- Comparar dos fotos con una cortina que se arrastra: a un lado se ve una y al otro la otra, con el mismo zoom.
- Editor en el visor: recortar y enderezar, luz y color con un ajuste automático, y nueve efectos que se combinan. "Guardar" copia antes la original a la carpeta oculta "Originales de Chrono", y "Volver a la original" la devuelve.
- Videos MP4, M4V, MKV, WebM, MOV, AVI, WMV, FLV, TS, M2TS, MTS, MPG, MPEG, 3GP y OGV, reproducidos con libmpv: pistas de audio, subtítulos (del archivo o de un archivo al lado), capítulos, vista previa en la barra de progreso, velocidad, mini reproductor, guardar o copiar un fotograma y seguir donde quedó un video largo. Responde a las teclas multimedia de Windows.
- Biblioteca con Recientes, Favoritos, álbumes y carpetas, en una barra lateral que se reordena arrastrando, se pliega a íconos o se esconde. Las fotos se ven enteras, en un mosaico de filas, o recortadas en tarjetas iguales.
- En la biblioteca se pueden marcar varias fotos a la vez y arrastrarlas a otro programa o a una carpeta, como desde el Explorador.
- Clic derecho sobre una foto: copiar la imagen o su ruta, guardar como, cambiar tamaño, imprimir, abrir con otro programa, mostrar en la carpeta y establecer como fondo de pantalla eligiendo qué parte de la foto se usa.
- Todo se maneja también con el teclado. La lista de atajos está en el botón del teclado, en el encabezado de la biblioteca.
- Tema claro u oscuro (o el de Windows), sonidos propios para el día y la noche, y punteros del mouse propios.

## Instalar

El programa y el instalador vienen en inglés. El español se elige en Settings › General › Language / Idioma, y cambia en el momento.

El instalador está en la [última versión publicada](https://github.com/fleshsounds/chrono/releases/latest): `Chrono_2.1.0_x64-setup.exe`. No está firmado, así que Windows puede mostrar un aviso antes de abrirlo.

Es por usuario y no pide permisos de administrador. Registra los formatos admitidos y "Open with Chrono" ("Abrir con Chrono" una vez que se elige el español); qué programa abre cada tipo de archivo se sigue eligiendo en la Configuración de Windows.

Chrono guarda su biblioteca en `%APPDATA%\UMA Applications\Chrono 2` y las miniaturas en `%LOCALAPPDATA%\UMA Applications\Chrono 2\cache` (1 GiB como máximo).

## Compilar

Hace falta Windows 10 u 11 de 64 bits con las Build Tools de Visual Studio 2022 (el compilador de C++ y el SDK de Windows), CMake 3.25 o posterior y Ninja.

El motor de video no está en este repositorio. Antes de compilar, dejá en `vendor\libmpv-2.dll` una compilación LGPL de libmpv para Windows de 64 bits, por ejemplo la del archivo `mpv-dev-lgpl-x86_64-*.7z` de [zhongfly/mpv-winbuild](https://github.com/zhongfly/mpv-winbuild/releases). Chrono se probó con la del 15 de octubre de 2026 (mpv `e9aac03ab`), que ese repositorio ya no publica.

```powershell
.\build.cmd   # deja build\Chrono.exe y copia libmpv-2.dll a su lado
```

`build.cmd` busca las Build Tools en su carpeta de instalación por defecto.

```powershell
.\build\Chrono.exe                          # abre la biblioteca
.\build\Chrono.exe "C:\Fotos\recuerdo.jpg"  # abre el visor
```

El instalador se arma con NSIS desde WSL: `MAKENSIS=/ruta/a/makensis.exe tools/bundle.sh` compila y deja `release/Chrono_2.1.0_x64-setup.exe`.

## Cómo está hecho

- `src/viewer*.cpp` es el visor, `src/library*.cpp` la biblioteca, `src/player.*` los videos, `src/edit*` y `src/viewer_edit.*` el editor, `src/sounds.*` los sonidos y `src/store.cpp` los datos. Los textos están todos en `src/words.inc`, en los dos idiomas.
- Cada ventana se dibuja con Direct2D y DirectWrite y se muestra con DirectComposition, así el escritorio se ve detrás. Las fotos se decodifican con WIC en hilos aparte; la ventana nunca espera por una.
- El editor dibuja con Direct3D 11 (`src/edit.hlsl`) lo mismo en pantalla que al guardar.
- Las imágenes del logotipo y los sonidos van dentro del ejecutable. `tools/gen-assets.py`, `tools/gen-cursors.py` y `tools/gen-icons.py` generan los archivos de `res/` y los `.inc` de `src/` a partir de `assets/`; solo hay que correrlos de nuevo si cambia una imagen, un sonido, un puntero o un ícono.

## Componentes de terceros

- [mpv](https://mpv.io) (libmpv, con las bibliotecas de FFmpeg), con licencia LGPL. El instalador lo incluye sin modificaciones; el detalle está en `installer/AVISO-DE-TERCEROS.txt`.
- [Opus](https://opus-codec.org) 1.5.2, de la que se usa el decodificador CELT (`third_party/opus`), con licencia BSD.
- Íconos de [Lucide](https://lucide.dev), con licencia ISC.
