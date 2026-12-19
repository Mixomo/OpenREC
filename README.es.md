<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/logo-light.svg">
  <img alt="OpenREC" src="docs/logo-light.svg" width="360">
</picture>

<p><b>Grabadora de pantalla nativa y rápida para Windows: codificación por hardware, audio multipista y overlay de métricas integrado.</b></p>

<p>
  <img alt="Windows 10 | 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-2C2D31?style=flat-square&logo=windows&logoColor=white">
  <img alt="x64 | x86" src="https://img.shields.io/badge/arquitectura-x64%20%7C%20x86-2C2D31?style=flat-square">
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-E5484D?style=flat-square&logo=cplusplus&logoColor=white">
  <img alt="Graba DirectX 9-12 | Vulkan | OpenGL" src="https://img.shields.io/badge/graba-DirectX%209%E2%80%9312%20%7C%20Vulkan%20%7C%20OpenGL-2C2D31?style=flat-square">
  <img alt="Media Foundation" src="https://img.shields.io/badge/Media%20Foundation-MFT-2C2D31?style=flat-square">
  <img alt="Español | English" src="https://img.shields.io/badge/interfaz-Espa%C3%B1ol%20%7C%20English-E5484D?style=flat-square">
</p>

<p><a href="README.md">English</a> &nbsp;·&nbsp; <b>Español</b></p>

<br>

<img src="docs/screenshots/record.png" alt="Página Grabar de OpenREC: qué grabar, fotogramas por segundo y relación de aspecto" width="860">

</div>

<br>

## Descripción

OpenREC es una grabadora de pantalla para Windows 10 y 11 construida directamente sobre la plataforma:
DXGI Desktop Duplication y Windows.Graphics.Capture para capturar, una cadena en la GPU sin copias para
la conversión de color y los overlays, MFT de Media Foundation controlados a mano, WASAPI para el audio y
ETW para medir los fotogramas. Juegos y apps con cualquier API gráfica —Direct3D 9 a 12, Vulkan, OpenGL— se
capturan igual, y el overlay de métricas indica la API que usa cada uno. Se distribuye como **un único `.exe` autónomo**: sin runtimes, sin redistributables y
sin servicios en segundo plano.

## Lo más destacado

| | |
|---|---|
| **Codificación por hardware** | NVIDIA NVENC, AMD AMF e Intel Quick Sync en cada GPU, con copia cero cuando el codificador está en la GPU que captura. H.264, HEVC (8/10 bits) y AV1. |
| **HDR** | Captura FP16 de un escritorio HDR, grabada como HDR10 (BT.2020 + PQ) o convertida a SDR. |
| **Audio multipista** | Varias salidas, micrófonos y aplicaciones concretas, mezcladas en estéreo, 5.1 o 7.1, con una pista separada por fuente si se quiere. |
| **Overlay de métricas** | FPS de la aplicación, 1 % / 0,1 % low, gráfico de tiempos y telemetría de CPU/GPU/RAM, en pantalla, en el vídeo o en ambos. |
| **Teclas y puntero** | Overlay de pulsaciones, atajos y clics; resaltado del puntero y efectos de clic (anillos, toque estilo Android, gota de agua). |
| **Benchmark** | Mide cada codificador en tu equipo y recomienda códec, fotogramas por segundo y bitrate. |
| **Herramientas** | Capturas (PNG/JPEG), grabación de solo audio y exportación de pistas, canales o vídeo sin recodificar, y GIF animados. |
| **Recortar** | Abre la última grabación (o cualquier audio o vídeo) y recorta los dos extremos: forma de onda, reproducción con la barra espaciadora, zoom, y el recorte guardado junto al original. |
| **Más formatos** | Contenedores MKV, MOV, AVI y WebM y audio MP3 para vídeos, convertidos por el ffmpeg incluido; MP4 con *inicio rápido* para que el vídeo se reproduzca mientras se descarga. |
| **Nativa y ligera** | Diseño Fluent con Mica, DPI por monitor, español e inglés, versiones de 64 y 32 bits. |

## Capturas

<table>
  <tr>
    <td width="50%" valign="top"><img src="docs/screenshots/video.png" alt="Página Vídeo"><br><sub><b>Vídeo</b> — códec, codificador, control de tasa, fps y sincronía con la pantalla</sub></td>
    <td width="50%" valign="top"><img src="docs/screenshots/audio.png" alt="Página Audio y mezclador"><br><sub><b>Audio y mezclador</b> — canales, pistas, códecs y el mezclador en vivo</sub></td>
  </tr>
  <tr>
    <td width="50%" valign="top"><img src="docs/screenshots/overlay.png" alt="Página Overlay de métricas"><br><sub><b>Overlay de métricas</b> — en pantalla o en el vídeo, diseño y contenido</sub></td>
    <td width="50%" valign="top"><img src="docs/screenshots/keysmousepointer.png" alt="Página Teclas, ratón y cursor"><br><sub><b>Teclas, ratón y cursor</b> — overlay de teclas y clics, modos del cursor y efectos de clic</sub></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img src="docs/screenshots/tools.png" alt="Página Herramientas" width="50%"><br><sub><b>Herramientas</b> — capturas y exportación de pistas, canales, vídeo, AC-3 y GIF</sub></td>
  </tr>
</table>

## Requisitos

| | Mínimo |
|---|---|
| **Sistema** | Windows 10 u 11, de 64 o 32 bits |
| **GPU para grabar** | Cualquier GPU de clase DirectX 11 (nivel 11_0): cualquier driver de Windows 10 de la última década. Es la interfaz por la que las APIs de captura de Windows y los codificadores por hardware se pasan los fotogramas, no un límite de lo que se puede grabar |
| **GPU para la interfaz** | Direct3D 10.x o el renderizador por software WARP |
| **CPU** | SSE2 (no necesita AVX) |
| **Codificación por hardware** | Cualquier GPU cuyo driver ofrezca un MFT codificador: NVENC, AMF o Quick Sync (AV1: RTX 40, RX 7000, Arc / Core Ultra); si no, los codificadores por software de Windows |

## Primeros pasos

1. Descarga la última versión desde la página de [**Releases**](https://github.com/Mixomo/OpenREC/releases):
   - `OpenREC-<versión>-win-x64.zip`: Windows 10/11 de 64 bits (recomendado)
   - `OpenREC-<versión>-win-x86.zip`: Windows 10 de 32 bits

   O descarga los mismos archivos desde el [espejo de SourceForge](https://sourceforge.net/projects/openrec/files/):

   [![Descargar OpenREC](https://a.fsdn.com/con/app/sf-download-button)](https://sourceforge.net/projects/openrec/files/latest/download)

2. Extrae la carpeta completa en cualquier sitio donde puedas escribir: Escritorio, Documentos, un USB.
3. Ejecuta **`OpenREC.exe`**. Sin instalador, sin permisos de administrador y sin runtimes que instalar.

En el primer inicio OpenREC muestra el hardware que ha encontrado y ofrece un benchmark corto que elige
el mejor codificador y los ajustes para tu equipo; no se ejecuta nada hasta que eliges **Iniciar
benchmark** u **Omitir**.

| | |
|---|---|
| **Grabaciones** | `Vídeos\OpenREC` por defecto; se cambia en la página *Grabar* (*Guardar → Carpeta de salida*) o en *Ajustes* |
| **Ajustes** | `settings.ini` junto a `OpenREC.exe`: la versión es portable. Borra `OpenREC.portable` para guardarlos en `%APPDATA%\OpenREC`. *Importar* / *Exportar*, al pie del menú de pestañas, guardan una copia en cualquier archivo o la cargan (p. ej. para llevarlos a otro PC) |
| **Actualizar** | Sustituye los archivos de la carpeta; `settings.ini` se conserva |
| **Desinstalar** | Borra la carpeta |
| **Opcional** | La temperatura y el consumo de la CPU necesitan el driver gratuito [PawnIO](https://pawnio.eu), que se ofrece en *Hardware → Sensores de CPU* |

La carpeta de la release contiene `OpenREC.exe`, `aften.dll` (el codificador AC-3), el marcador
`OpenREC.portable`, un `README.txt` breve y las licencias de terceros.

## Funciones

### Captura

- **Pantalla completa** con Windows.Graphics.Capture en Windows 11 24H2 o posterior (sin borde, cada refresco,
  al ritmo del monitor y sin dejar a PresentMon sin datos), o con DXGI Desktop Duplication en sistemas anteriores
  o si se elige en *Vídeo*; ambos incluyen los overlays en pantalla (RTSS, FrameView, Steam). Mientras se graba
  una pantalla completa con Windows.Graphics.Capture, Windows compone la pantalla, así que un juego a pantalla
  completa pierde *Independent Flip* y G-Sync / FreeSync (medido con PresentMon: *Composed: Flip* de principio a
  fin); con Desktop Duplication sigue en *Hardware: Independent Flip*. Para un juego concreto, lo mejor es el modo ventana con la captura de juego.

- **Una ventana** con Windows.Graphics.Capture, aunque esté tapada y sin el borde amarillo.

- **Captura de juego** (modo ventana, opcional): OpenREC carga un pequeño hook (`openrec-hook64.dll` /
  `openrec-hook32.dll`) en un juego Direct3D 9, 9Ex, 10, 11 o 12, Vulkan u OpenGL y copia cada fotograma
  ahí, antes de que se muestre. Los juegos Vulkan lo cargan como capa de Vulkan, que OpenREC registra para
  el usuario actual solo mientras está abierto con la opción activada (y la quita al cerrarse): los
  programas Vulkan abiertos con OpenREC cerrado nunca la cargan, y un juego Vulkan abierto antes que OpenREC
  se graba como ventana hasta que se reabra.
  Los juegos OpenGL pasan por `WGL_NV_DX_interop2`; el Present de Direct3D 9 se intercepta con Microsoft
  Detours. Los juegos que se ejecutan como administrador también: Windows pide permiso (UAC) para cargar el
  hook al empezar a grabar, o ninguno tras **Reiniciar como administrador** (junto a la opción).

  Windows.Graphics.Capture hace que el compositor del escritorio se encargue del juego (*Composed: Flip*), lo que apaga G-Sync / FreeSync y hace que el movimiento dé tirones en pantalla al grabar.
  Con la captura de juego, el juego sigue en *Hardware: Independent Flip* con VRR y el vídeo tiene exactamente
  un fotograma por cada uno del juego: el juego conserva su propio ritmo de fotogramas al grabar,
  mientras que con la captura de ventana pasa a seguir los pasos de refresco del compositor.

  Funciona con juegos de 32 y 64 bits, con back buffers HDR10 y scRGB (también FP16 en OpenGL y Direct3D 9),
  de 10 bits y con multisampling. Si el hook no se puede usar (juego Vulkan abierto antes que OpenREC, permiso UAC
  denegado, faltan archivos, se detecta un anti-cheat o generación de fotogramas con su propia swap chain:
  XeSS-FG, DLSS-G, FSR frame generation, cuyos fotogramas generados el hook no puede copiar de forma segura),
  la ventana se graba (fotogramas generados incluidos; *Juegos con generación de fotogramas* vuelve a usar
  la captura de juego con ellos, con un aviso: puede provocar un fallo de la GPU) con
  Windows.Graphics.Capture como siempre y la app dice por qué.

  OpenREC nunca se queda esperando a la GPU del
  juego: si el juego deja de completar fotogramas (se cuelga, se reinicia el driver), la grabación se detiene
  a los 3 s y el archivo se guarda.

  **No lo uses en juegos online con
  anti-cheat**: una DLL inyectada puede hacer que sancionen la cuenta.

- **Resolución**: nativa, menor o mayor que la pantalla (escalada por la GPU: 4K u 8K desde una pantalla
  1440p), de una lista que muestra el ancho × alto real según la relación de aspecto elegida, o cualquier
  altura personalizada. H.264 llega a 4096 por lado; HEVC y AV1, a 8192.

- **Relaciones de aspecto**: nativa, 16:9, 16:10, 21:9, 32:9, 4:3, 3:2, 1:1, 4:5 y 9:16, con barras, nunca deformada.

- **Fotogramas por segundo**: de 1 a 500, marcados por un reloj de pared que descarta (y cuenta) los
  fotogramas tardíos para que audio y vídeo no se desincronicen. Hay botones con las tasas que dividen la
  frecuencia de la pantalla y con las habituales en juegos y competitivo
  (30, 60, 120, 144, 165, 180, 240, 360, 480; atenuadas las que superan la frecuencia del monitor), y un aviso cuando
  la elegida no divide la frecuencia. Por encima de unos 240 fps el codificador tiene poco margen; existen
  monitores de 540 a 1000 Hz, pero grabar tantos fotogramas no es práctico.

- **Comparar tasas de fotogramas** (*Vídeo → Comparar tasas de fotogramas*): la misma captura grabada como
  varias salidas, cada una tomando imagen nueva a su propia tasa. **Cuadrícula**: 2 a 4 salidas a tamaño
  completo en un solo vídeo más grande que va a la tasa más alta (2 lado a lado, 3 o 4 en dos filas: el doble
  de ancho que la captura, y el doble de alto con 3 o 4, así que HEVC o AV1; una salida más lenta conserva su
  imagen hasta su siguiente turno). **Partida**: A / B en una sola salida, la mitad izquierda a una tasa y la
  derecha a otra, con una línea fina entre ambas. **Archivos**: 2 a 4 vídeos completos grabados a la vez, cada
  uno a su tasa y con el audio, con el número de salida y la tasa en el nombre (`…_1-120fps.mp4`); cada archivo
  usa su propio codificador (NVENC admite 8 a la vez). Con *Métricas en el vídeo* activado, cada salida lleva
  su propio panel con sus FPS, tiempo de fotograma, gráfica y mínimos (los sensores son comunes). El puntero se
  dibuja en todas las salidas.

- **Sincronizar con el monitor** (activado por defecto; captura de ventana y pantalla completa con Windows.Graphics.Capture): cada fotograma se toma a mitad
  de un refresco, enganchado al vblank del monitor, así una tasa que divide la frecuencia toma fotogramas
  mostrados a intervalos iguales, sin tirones por tomar justo en el cambio. Windows.Graphics.Capture ya no queda limitado a 60 fps por Windows.

- **Tasa de fotogramas variable (VRR)** (páginas *Grabar* y *Vídeo*, apagada por defecto): cada imagen nueva se
  guarda una vez, con el instante en que se mostró, en vez de repetirla o saltarla para encajar en una tasa fija;
  el archivo conserva el ritmo real del juego (sin tironeo cuando sus fps varían) y los fps elegidos pasan a
  ser el máximo. Exacta con *Captura de juego* (el instante del Present en el hook); la captura de ventana y de
  pantalla usan los tiempos en que Windows compone los fotogramas. MP4, MP4 fragmentado y MPEG-PS. Se ve fluida
  en un monitor con VRR y un reproductor que respete los tiempos (mpv); los navegadores y webs como YouTube la
  pasan a tasa fija. En la comparación de tasas cada salida sigue tomando imágenes a su propia tasa, y el vídeo
  (cuadrícula, división) o cada archivo las guarda en el instante en que el juego las mostró: la salida más
  rápida muestra el ritmo real del juego junto a las tasas fijas.

- **Cuenta atrás** de 3, 5 o 10 s antes de empezar, en la página *Grabar* y sobre la zona a grabar (nunca en
  la grabación); pulsa iniciar otra vez para cancelarla.

- **Ocultar OpenREC en las capturas**: la ventana principal queda fuera de toda captura (la de OpenREC,
  capturas de pantalla y otros grabadores) aunque tú la sigas viendo.

- **Puntero**: visible, oculto, resaltado (halo suave) o solo los clics. Los clics se dibujan como anillos de
  color, como el toque de Android (un círculo translúcido que sigue al puntero mientras el botón está
  pulsado) o como una gota de agua; la página *Teclas, ratón y cursor* tiene un área para probar cada uno.

### Vídeo

- **Códecs**: H.264, HEVC Main/Main10 y AV1.

- **Más contenedores** (convertidos por el ffmpeg incluido al terminar la grabación): **MKV**, **MOV**, **AVI**
  y **WebM**. La grabación se escribe primero en MP4 y luego se convierte: MKV y MOV copian el vídeo tal cual
  (rápido); AVI solo admite H.264, así que otros códecs se recodifican a H.264; WebM admite VP9/AV1 y Opus,
  así que su vídeo se recodifica (lento en grabaciones largas).

- **Inicio rápido de MP4** (activado por defecto): el índice del MP4 va al principio del archivo, así que el
  vídeo se reproduce mientras se descarga o se sube (web, mensajería). Sin efecto en MP4 fragmentado.

- **Contenedores**: MP4, MP4 fragmentado (sigue siendo reproducible tras un cuelgue; solo H.264, así
  que HEVC pasa a MPEG-PS y AV1 a MP4) y MPEG-PS `.mpg` (el escritor MPEG-2 de Windows; una sola pista de
  audio: las pistas por fuente pasan a la mezcla). Las versiones anteriores guardaban estos archivos como
  `.ts`, pero también son MPEG-PS.

- **Codificadores**: todos los que expone el driver de cada GPU, más los de software de Windows. Al
  arrancar se prueba cada uno en 8 y 10 bits; los que el chip no puede usar se marcan y se omiten.

- **Rutas de datos**: copia cero, copia entre GPUs o memoria del sistema (codificadores por software).

- **Control de tasa**: CBR, VBR con pico limitado o calidad constante; GOP de 2 s, sin B-frames.

- **HDR**: captura FP16 (scRGB) con el HDR de Windows activo; salida HDR10 o SDR ajustada al nivel de
  blanco SDR de Windows. Si el codificador (Intel QSV, HEVC por software) omite el color, se añade al VUI.

### Audio

- Fuentes: **salida** (loopback de un dispositivo), **entrada** (micrófono, línea) y **aplicación** (un
  proceso y sus hijos; por defecto, la app de la ventana capturada), mezcladas a 48 kHz en estéreo, 5.1 o 7.1.

- Cada fuente pasa por un búfer de 40 ms con un remuestreo suave que compensa la deriva, así los relojes
  ligeramente distintos de cada dispositivo nunca producen clics ni chasquidos.

- Mezclador visual con vúmetro por canal (activo también sin grabar), volumen de −60 a +12 dB y
  silencio, ajustables durante la grabación.

- Todos los deslizadores de la app tienen a su derecha una casilla para escribir el valor exacto (se aplica con Enter,
  Esc cancela) y vuelven a su valor predeterminado con doble clic.

- **MP3 para vídeos**: el audio de un vídeo puede ser MP3 (estéreo, codificado por ffmpeg al terminar la
  grabación). Su origen es el AAC de la grabación, así que se codifica dos veces; el audio sin pérdidas y el
  AC-3 conservan su códec y solo se convierten si el contenedor lo exige.

- **Pistas**: solo la mezcla, la mezcla más una pista por fuente, o una pista por fuente.

- **Códecs**: AAC de 96 a 320 kbit/s (hasta 5.1), FLAC o ALAC (sin pérdidas; para 7.1, FLAC), o **AC-3
  (Dolby Digital)** de 192 a 640 kbit/s hasta 5.1, en MP4 y MPEG-PS, con una pista AC-3 por fuente si se
  separan las pistas.

- **Solo audio** en M4A (AAC/ALAC), FLAC, WAV, MP3 o AC-3 (`.ac3`); los formatos de una pista generan un
  archivo por pista.

- **Solo vídeo**: el tercer tipo de grabación de la página *Grabar*; un archivo de vídeo sin ninguna pista de
  audio (ni siquiera se abre el mezclador).

- **AC-3** lo codifica el codificador Dolby Digital de Windows en mono y estéreo, y el codificador libre
  incluido [Aften](https://aften.sourceforge.net) en multicanal. AC-3 no tiene modo 7.1: una mezcla 7.1 se
  graba en 5.1; WAV, FLAC y ALAC conservan el 7.1 completo.

### Overlay de métricas

- **FPS de la aplicación** (actual, media, mín./máx., 1 % y 0,1 % low), ms por fotograma y un gráfico de
  tiempos que marca los tirones en rojo. Se leen de los eventos *Present* de DXGI, Direct3D 9 y del kernel
  gráfico (DxgKrnl) por ETW —los del kernel cuentan también Vulkan, OpenGL y la generación de fotogramas del
  driver— y, si no hay, de los cambios del contenido capturado. ETW necesita permisos de administrador o
  pertenecer al grupo *Usuarios del registro de rendimiento*; sin ninguno de los dos, la tarjeta Fuentes de
  datos ofrece **Reiniciar como administrador**.

- En vivo sin grabar: el overlay sigue a la ventana o pantalla elegida en cuanto la cambias y se redibuja
  a la frecuencia del monitor.

- **CPU**: uso, frecuencia efectiva, consumo, temperatura, carga y temperatura por núcleo, núcleos P/E.
  **GPU**: uso, frecuencia, consumo, temperatura, hotspot, temperatura de memoria, ventilador y VRAM. **RAM**.

- **Personalizable**: estilo completo, compacto o mínimo; escala, ancho, fuente, fondo, opacidad,
  desenfoque, radio de esquinas, todos los colores y todos los umbrales de aviso.

- **En pantalla** (deja pasar los clics y no sale en ninguna captura) y/o **dentro del vídeo**; en modo
  edición los paneles se arrastran y redimensionan.

### Overlay de teclas y ratón

Pulsaciones, atajos, botones del ratón y rueda, en pantalla y/o en el vídeo, movible y redimensionable.
El modo *solo combinaciones* nunca muestra lo que escribes.

### Herramientas

- **Recortar**: abre automáticamente la última grabación (o cualquier audio o vídeo que importes) y deja
  recortar los dos extremos libremente sobre una barra con la forma de onda del archivo. El monitor muestra
  el vídeo con su tamaño, relación de aspecto y tasa de fotogramas originales; la barra espaciadora reproduce
  el recorte desde el cabezal (el sonido por ffplay, la imagen del vídeo por una tubería de ffmpeg). La barra
  hace zoom con los botones, el deslizador o la rueda del ratón (alrededor del puntero), y el clic derecho
  arrastrado desplaza la vista. *Guardar recorte* escribe `nombre-trim.mp4` (vídeo, H.264 + AAC) o
  `nombre-trim.m4a` (audio) junto al original.

- **Capturas** en PNG o JPEG desde el botón, la bandeja, la barra de grabación o el atajo; mientras se
  graba se toman del propio fotograma grabado.

- **Exportar** cualquier grabación sin recodificar el vídeo: pistas de audio a WAV, FLAC, MP3, M4A o
  **AC-3 (Dolby Digital)**; canales separados a WAV mono (`_L`, `_R`, `_C`, `_LFE`…); solo el vídeo; o
  **vídeo + AC-3**: el vídeo copiado tal cual con cada pista de audio convertida a AC-3, en un MP4 nuevo.

- La exportación **AC-3** crea un `.ac3` por pista (la mezcla o cada stem), o pistas AC-3 junto al vídeo
  copiado, hasta 5.1, de 192 a 640 kbit/s. Las pistas 7.1 se reducen a 5.1 (canales laterales y traseros
  sumados a −3 dB).

- **GIF animado** de una grabación o de un tramo (inicio y duración), codificado por OpenREC:

  - alto (original, de 720p a 160p o cualquier valor) y de 1 a 100 fps (los presets de la grabación que
    entran: divisores del monitor y tasas habituales; el GIF guarda la duración en centésimas de segundo, así
    que 100 es el límite del formato, y por encima de 50 la mayoría de los decodificadores —navegadores,
    Discord— lo reproducen más lento: la app lo avisa), velocidad del 25 al 400 %, límite de fotogramas;

  - de 2 a 256 colores, una paleta para todo el GIF o una por fotograma, y tramado (ninguno, Floyd–Steinberg u ordenado);

  - atajos de calidad de *Máxima* a *Mínima*, más una tolerancia entre fotogramas (compresión con pérdida):
    de cada fotograma solo se guarda la zona que cambia, y los fotogramas idénticos se fusionan;

  - repetición infinita, una vez o N veces. Las grabaciones HDR10 se convierten a SDR.

### Benchmark y optimización de CPU

- Mide los fotogramas por segundo que sostiene cada codificador a la resolución de la pantalla que se
  graba y el rendimiento de mezcla de audio de un hilo de CPU. Se ejecuta en un proceso hijo, así que un
  fallo del driver no cierra la aplicación.

- Recomienda codificador, códec, resolución, fps y bitrate con 1,5× de margen (el juego comparte la GPU),
  HDR10 si la pantalla está en HDR y la disposición de audio de la salida predeterminada.

- La **optimización de CPU** (activa por defecto) evita que EcoQoS frene OpenREC en segundo plano y, en
  Ryzen con varios CCD, mantiene sus hilos en el CCD que el juego usa menos (el que no tiene 3D V-Cache
  en los modelos X3D).

### Interfaz

- Diseño Fluent con Mica, tarjetas y navegación lateral; aspecto **OpenREC** (grafito y rojo) o
  **Windows** (tema y color de énfasis del sistema).

- Español e inglés, según Windows por defecto; los overlays usan el mismo idioma.

- DPI por monitor, con escala de la interfaz (75–200 %) y tamaño de texto (80–150 %) independientes. Ningún texto se corta
  en ninguna combinación: las filas cuyo control no entra al lado del texto lo ponen debajo, el texto se ajusta dentro de
  su tarjeta y los grupos de botones pasan a más líneas.

- **Barra de grabación**: barra flotante (nunca se graba) con el tiempo, pausar y detener, más hasta 8
  accesos rápidos que se eligen y ordenan en *Ajustes → Barra de grabación*: micrófonos, sonido del
  equipo, sonido de la app capturada (para dejar solo el micrófono), captura, mostrar / ocultar puntero, aspecto del puntero (normal, resaltado, solo clics, oculto),
  teclas y ratón en el vídeo / en pantalla, métricas en el vídeo / en pantalla, mover paneles y abrir
  OpenREC. Todos funcionan en mitad de la grabación; al pasar el ratón se ve su nombre y estado. Pausa,
  cambia lo que necesites y reanuda.

  Por defecto queda a la vista también sobre apps y juegos a
  pantalla completa (nunca en la grabación). Cualquier ventana encima de un juego hace que Windows lo
  componga, lo que apaga el VRR mientras se ve, y algunos drivers no lo vuelven a activar hasta que el juego
  recrea su swap chain: para jugar, apaga *Sobre juegos en pantalla completa* y la barra (y el aviso de
  grabación guardada) se aparta mientras un juego a pantalla completa está delante (vuelve con Alt+Tab).

  El atajo *Mostrar / ocultar barra de grabación* (Ctrl+Mayús+F5, configurable) la
  muestra u oculta en cualquier momento, también sobre un juego a pantalla completa.

- **Bandeja**: cerrar la ventana envía OpenREC a la bandeja o lo cierra, y minimizar va a la barra de tareas
  o a la bandeja; las dos cosas se eligen en *Ajustes*, junto con *Iniciar con Windows* (oculto en la
  bandeja). El clic derecho en el icono muestra el estado y el tiempo, iniciar / detener / pausar, captura,
  qué grabar (tipo, pantalla o ventana), silenciar micrófonos, sonido del equipo y la app capturada, modo del puntero y efecto
  de clic, los overlays, la carpeta de grabaciones y la última grabación, y esas mismas opciones.

- **Presets**: guarda toda la configuración con un nombre y cámbiala desde el desplegable al pie del menú
  de pestañas, junto a *Importar* / *Exportar* configuración; ahí también se renombran o eliminan. El preset
  fijo *Predeterminado* (el primero de la lista, con el que arranca una instalación nueva) vuelve a la
  configuración neutral para grabar apps y pantalla: pantalla completa, H.264 a 60 fps, sin captura de
  juego, tasa variable, métricas ni overlays, y la barra de grabación siempre a la vista. Conserva idioma,
  aspecto, carpeta de grabaciones, bandeja y atajos, y no se puede sobrescribir, renombrar ni eliminar.

- **Aviso de guardado**: al detener desde la barra de grabación o un atajo aparece un ✓ verde con el nombre
  del archivo (rojo si no se pudo guardar); sobre un juego a pantalla completa solo si la barra también, por lo mismo.

- Página **Atajos** propia con atajos globales reasignables; cada uno indica si está activo, sin asignar,
  repetido o en uso por otra app:

  | Acción | Predeterminado |
  |---|---|
  | Iniciar / detener | `Ctrl` `Mayús` `F6` |
  | Pausar / reanudar | `Ctrl` `Mayús` `F7` |
  | Captura | `Ctrl` `Mayús` `F8` |
  | Silenciar micrófonos | `Ctrl` `Mayús` `F9` |
  | Overlay de métricas | `Ctrl` `Mayús` `F10` |
  | Overlay de teclas | `Ctrl` `Mayús` `F11` |
  | Silenciar sonido del equipo | — |
  | Mostrar OpenREC | — |
  | Silenciar la app capturada | — |

## Sensores de CPU

El uso y las frecuencias salen de los contadores de rendimiento de Windows, y las GPUs NVIDIA se leen
con NVML. La temperatura y el consumo de la CPU necesitan un driver de kernel:

- **PawnIO** (integrado, 64 bits): *Hardware → Sensores de CPU → Activar*. PawnIO es un driver firmado y
  de código abierto ([pawnio.eu](https://pawnio.eu)); si falta, OpenREC enlaza a su instalador oficial.
  Como PawnIO solo acepta procesos elevados, OpenREC abre una pequeña copia elevada de sí mismo (un
  aviso de UAC) que solo *lee* registros de temperatura y energía con las funciones de lectura de los
  módulos `IntelMSR` y `AMDFamily17` incluidos, y comparte los valores por una memoria que solo tu
  usuario puede abrir. Se cierra junto con OpenREC. Tras **Reiniciar como administrador** (en la misma
  tarjeta) el proceso auxiliar arranca sin aviso.

  - **Intel**: temperatura por núcleo y del paquete (respecto a TjMax), consumo del paquete y de los núcleos (RAPL).

  - **AMD Ryzen** (Zen 1–5): Tctl/Tdie, temperatura por CCD, consumo del paquete y de los núcleos.

- Como alternativa, **HWiNFO64** (con *Shared Memory Support*) o **LibreHardwareMonitor**, si están abiertos.

<details>
<summary><b>Línea de comandos</b></summary>

<br>

| Argumento | Uso |
|---|---|
| `--tray` | Arranca minimizado en la bandeja |
| `--page=record\|video\|audio\|overlay\|input\|tools\|settings\|hardware` | Abre en una página |
| `--benchmark` | Ejecuta el benchmark en cuanto termina la prueba de codificadores |
| `--no-welcome` | No muestra el diálogo del primer inicio |
| `--bench-worker <resultado> <progreso> <pantalla> [es\|en]` | Proceso hijo del benchmark (lo lanza la GUI) |
| `--selftest <log> clave=valor…` | Prueba sin interfaz |

Claves del self-test: `codec=`, `encoder=`, `seconds=`, `fps=`, `bits=10`, `channels=`, `acodec=`,
`container=mp4|fmp4|ps`, `tracks=mix|both|sources`, `kind=videoonly`, `kind=audio afile=m4a|alac|flac|wav|mp3|ac3`, `acodec=aac|flac|alac|ac3`, `ac3kbps=`,
`mode=window target=`, `game=1` (captura de juego), `gamefg=1` (también con generación de fotogramas), `vfr=1` (tasa variable), `vklayer=1|0` (registra / quita la capa de Vulkan y sale), `gcpush=1` (la captura de juego recibe los handles como con los juegos ejecutados como administrador), `display=`, `src=out[:dispositivo],in[:dispositivo],app[:exe]` (`_` = espacio),
`tone=<dispositivo>`, `cursor=show|hide|highlight|clicks`, `clickfx=rings|touch|ripple`, `overlay=1`, `onscreen=1`, `keys=1`, `inputdemo=1`,
`sensors=1`, `lang=en|es`, `layout=full|compact|minimal`, `shot=1`, `screenshot=1 shotfmt=png|jpg`,
`export=<archivo> what=tracks|channels|video|videoac3|gif` (AC-3: `ac3kbps=`, `ac3backend=windows|aften`; GIF: `gifh=`, `giffps=`, `gifspeed=`, `gifcolors=`, `gifdither=none|fs|ordered`, `gifpal=global|frame`, `giftol=`, `gifloops=`, `gifmax=`, `gifstart=` / `giflen=` en décimas de segundo), `bench=1`, `benchiso=1`, `pawnio=1` (ejecutar elevado),
`pawnhelper=1` (camino completo de PawnIO con el aviso de UAC), `listaudio=1`.

</details>

<details>
<summary><b>Verificación</b></summary>

<br>

Probado en un i7-12700K con RTX 3090 e Intel UHD 770, grabando una pantalla de 2560×1440 a 180 Hz.
Cada archivo se inspeccionó con `ffprobe` y se decodificó completo con `ffmpeg` sin errores.

| Prueba | Resultado |
|---|---|
| NVENC H.264 / HEVC, copia cero, 1440p60 | ~0,3–1 ms por fotograma, sin descartes |
| NVENC HEVC 1440p a 120 / 144 / 240 fps | 0 / 0 / 1 descartados |
| Quick Sync H.264 / HEVC, copia entre GPUs | ~2,5–3,5 ms por fotograma |
| HEVC 10 bits SDR y HDR10 (NVENC y Quick Sync) | Main10, `smpte2084` / `bt2020` |
| MP4, MP4 fragmentado, MPEG-PS (`.mpg`) | correcto; en MPEG-PS queda una sola pista con la mezcla |
| Mezcla + una pista por fuente / solo fuentes | 3 / 2 pistas de audio |
| Solo audio: M4A AAC, M4A ALAC, FLAC, WAV, MP3 | correcto |
| Exportar pistas, canales separados, solo vídeo | correcto, respetando el orden de las pistas |
| Exportar AC-3: stems estéreo (Windows), 5.1 y 7.1→5.1 (Aften), x64 y x86 | `ac3`, distribución y bitrate esperados, cada canal a su nivel |
| Grabar AC-3: MP4 estéreo / 5.1 / 7.1→5.1, MPEG-PS 5.1, mezcla + 2 fuentes, solo audio `.ac3` | pistas AC-3 sincronizadas con el vídeo, todo decodifica |
| Exportar vídeo + AC-3 (MP4 con 3 pistas AAC) | vídeo copiado, 3 pistas AC-3 |
| Exportar GIF: todos los modos de paleta, tramado y tolerancia, de 160p a 1440p, 40 / 50 / 60 / 100 fps (duraciones de 3+2 / 2 / 2+1 / 1 cs, total exacto), tramo + velocidad, límite de fotogramas, repeticiones; desde MP4 H.264, `.mpg` HEVC y HEVC HDR10 | GIF válido (FFmpeg lo decodifica sin errores), número de fotogramas y duración exactos, 35 dB de PSNR frente al fotograma escalado por FFmpeg; HDR10 coincide con la conversión PQ→SDR de FFmpeg |
| Exportar vídeo / vídeo + AC-3 desde `.mpg` / `.ts` (H.264 y HEVC, MPEG-PS de OpenREC y un MPEG-TS real) | todos los fotogramas copiados bit a bit (MD5 decodificado idéntico) |
| AAC de 96 a 320 kbit/s, estéreo y 5.1 | el bitrate pedido en el archivo (5.1 a 160 se sube a 192: el codificador no tiene 160 ahí) |
| Mapeo de canales 5.1 / 7.1 (tono por canal) | cada canal a su nivel exacto |
| Captura de ventana, overlays, teclas, modos del puntero | correcto |
| Diseño de la interfaz (`OPENREC_LAYOUT_CHECK`): las 9 páginas, recorridas de arriba abajo, en 8 combinaciones de escala (75–200 %), tamaño de texto (80–150 %) y tamaño de ventana, en español e inglés y con varios estados de ajustes | 0 textos cortados por una tarjeta, la barra de desplazamiento o el borde de un botón (la prueba lee cada glifo dibujado y marca los que cruzan su borde de recorte); escribir un valor en la casilla de un deslizador y el doble clic lo aplican y lo guardan |
| Captura de juego: juego de prueba a 150 fps en un monitor de 180 Hz (D3D11, D3D12, HDR10; OpenREC de 64 bits con un juego de 32 y al revés), PresentMon 2.6 | el juego sigue en *Hardware: Independent Flip* a 6,67 ms durante la grabación; el contador de fotogramas del vídeo avanza de 1 en 1 (3588 de 3589 pasos en 24 s; con WGC, 260 repetidos y 260 perdidos en 9 s); una segunda y tercera grabación vuelven a enganchar tras quitarse el hook (las 7 API); vuelve a WGC si falta el hook |
| Captura de juego, Vulkan y OpenGL: el mismo juego de prueba (64 y 32 bits) y vkcube, PresentMon 2.6 | el juego mantiene su modo de presentación (*Hardware: Legacy Flip* a 6,67 ms, igual que sin grabar); el contador de fotogramas avanza de 1 en 1 (Vulkan 1962 de 1963 pasos, OpenGL 1962 de 1962); una segunda grabación reutiliza la capa / el hook; un juego Vulkan abierto antes de registrar la capa vuelve a WGC con un aviso para reiniciarlo; la capa solo está registrada mientras OpenREC está abierto (se quita al cerrarlo); un juego Vulkan abierto con OpenREC abierto se sigue capturando tras cerrar y volver a abrir OpenREC (815 de 815 pasos), y uno abierto con OpenREC cerrado no carga la capa |
| Juego ejecutado como administrador y **Reiniciar como administrador** | juego de prueba elevado (OpenREC no puede abrirlo para duplicar handles): se inyecta con `runas`, el hook entrega sus handles, 815 de 816 pasos +1; el botón abre un OpenREC elevado («OpenREC (Administrador)») en la misma página y con los mismos ajustes cuando el anterior se ha cerrado, y ahí la fila desaparece |
| Tasa variable: juego de prueba a 97 fps, máximo 150, captura de juego (Direct3D 9, 9Ex, 10, 11, 12, Vulkan, OpenGL), de ventana y de pantalla, MP4 / MP4 fragmentado (H.264) / MPEG-PS, comparaciones (archivos 150 / 60, cuadrícula 150 / 60, división 150 / 30); lo mismo a tasa fija | captura de juego, todas las APIs y contenedores: un fotograma por Present, cada 10,3 ms (524–531 fotogramas en 5,4 s, ninguno repetido), audio igual de largo que el vídeo (el MP4 fragmentado recibe la duración real de cada fotograma: sus fragmentos se miden con ellas); ventana / pantalla: los tiempos de composición (múltiplos de 6,7 ms); comparación: la salida de 150 cada Present, la de 60 326 fotogramas (60 por segundo, a 10,3 / 20,6 ms), la celda de 60 de la cuadrícula cambia unas 60 veces por segundo; tasa fija sin cambios |
| Captura de juego, un juego cuya fence nunca se completa (variable de prueba `OPENREC_GC_TEST_STUCK_FENCE` en el entorno del juego) | OpenREC no se cuelga: la grabación se detiene sola a los ~3 s con «el juego dejó de completar sus fotogramas en la GPU» y el archivo se guarda; después se volvieron a comprobar todas las APIs (pasos de 1 como antes) |
| Captura de juego, Direct3D 9 / 9Ex / 10, MSAA, FP16 y entrega de handles: el juego de prueba (64 y 32 bits), PresentMon 2.6 | el modo de presentación no cambia (9Ex mantiene *Hardware: Independent Flip*); el contador avanza de 1 en 1 en 1302–1306 de unos 1307 pasos (D3D9, 9Ex, D3D10, cada uno también con MSAA 4×; OpenGL con MSAA 4×, 1306 de 1306); OpenGL FP16 se graba como HDR; la entrega de handles que usan los juegos como administrador (forzada con `gcpush=1`) en D3D12 y D3D9 |
| Comparar tasas de fotogramas, juego de prueba a 240 fps con captura de juego: archivos 120 / 60 / 30 / 24, cuadrícula 60 / 30 / 20 y 120 / 60 / 30 / 24, partida 60 / 30 | archivos: cuatro HEVC de 2560×1440 a 120 / 60 / 30 / 24 fps, misma duración (5,47 s), cada uno con su pista AAC y su panel (41,7 ms en el de 24 fps), sin fotogramas descartados; cuadrícula de 3: 5120×2880, celdas que cambian exactamente cada 1 / 2 / 3 fotogramas; cuadrícula de 4 a 120 fps: 5120×2880 es más de lo que NVENC aguanta (58 de 654 fotogramas descartados); partida: mitades cada 1 / 2 fotogramas |
| Juego de prueba D3D12 a pantalla completa mientras se graba, PresentMon 2.6 | pantalla completa con Windows.Graphics.Capture: *Composed: Flip* de principio a fin; con Desktop Duplication: *Hardware: Independent Flip* todo el tiempo, ahora también al empezar y al parar (el aviso de guardado ya no sale encima del juego, donde lo pasaba a *Composed: Flip* unos 3 s; la barra de grabación se aparta igual) |
| Escalado desde 1440p: 3840×2160 y 7680×4320 (HEVC), 3840×2160 (H.264); 32:9 y 4:5 | tamaño correcto, decodifica; H.264 por encima de 4096 se rechaza con un mensaje |
| Efectos de clic: anillos, toque, gota de agua (clics simulados) | en el punto del clic, se desvanecen a tiempo |
| Capturas durante la grabación y sueltas | PNG / JPEG a resolución completa |
| Benchmark a 2560×1440 | NVENC HEVC ~430 fps, H.264 ~330; QSV HEVC ~280, H.264 ~290 → HEVC NVENC, 60 fps, 22 Mbps |
| PawnIO (Intel) | temperatura del paquete y de los 12 núcleos, consumo del paquete y de los núcleos |
| Versión de 32 bits | grabación, MPEG-PS, pistas 5.1, solo audio, exportación y benchmark correctos |

</details>

## Limitaciones conocidas

- **Formatos con ffmpeg**: MKV, MOV, AVI y WebM dependen del ffmpeg incluido (`ffmpeg.exe`, build GPL); WebM
  recodifica el vídeo, y FLAC o ALAC dentro de MOV o AVI pasan a ALAC o FLAC (sin pérdida a sin pérdida).
  La reproducción de Recortar usa `ffplay.exe`, incluido junto a OpenREC.exe; sin él, la reproducción no está
  disponible.

- **AV1** necesita RTX 40, Radeon RX 7000 o Intel Arc / Core Ultra; **AMD AMF** y la ruta AMD de PawnIO
  comparten el código probado pero no se han verificado en hardware AMD.

- Abrir todos los codificadores seguidos hace fallar de vez en cuando un driver de vídeo (≈1 de cada 8
  ejecuciones, x64 y x86). Por eso el benchmark se ejecuta en un proceso hijo y reintenta: 0 fallos en 10.

- **Versión de 32 bits**: sin reloj, consumo ni temperatura de NVIDIA (el driver solo trae `nvml.dll` de
  64 bits); los sensores PawnIO son solo de 64 bits.

- Las apps Electron presentan desde otro proceso de GPU, así que sus FPS se calculan con los cambios de la captura.

- La ventana del overlay en pantalla no se ve sobre juegos en pantalla completa exclusiva (en ventana sin
  bordes sí); ahí aparece al salir con Alt+Tab.

- **PresentMon** (2.x) marca 0 FPS mientras se graba una pantalla completa con Desktop Duplication (Windows
  anterior o la opción activada): Desktop Duplication le oculta los *Present*. Con Windows.Graphics.Capture,
  el método por defecto, no le afecta.

- **Captura de juego**: un juego Vulkan hay que abrirlo con OpenREC ya abierto (la capa de Vulkan se elige al
  iniciar el programa; uno abierto antes se graba como ventana hasta que se reabra); mientras OpenREC está
  abierto con la opción activada, la capa se carga (inactiva) en los programas Vulkan que se abran entretanto,
  y no se carga junto a EasyAntiCheat ni BattlEye. OpenGL necesita
  `WGL_NV_DX_interop2` (lo tienen los drivers de NVIDIA, AMD e Intel). Direct3D 9 (no 9Ex) no puede compartir
  memoria de GPU, así que sus fotogramas pasan por memoria del sistema: más carga de CPU y de bus que las
  demás APIs. En Direct3D 9 y 10 los fotogramas llegan a la grabación un fotograma del juego más tarde (sin
  efecto en la fluidez). Los fotogramas que genera el driver después de que el juego presenta (AMD Fluid
  Motion Frames, NVIDIA Smooth Motion) nunca existen dentro del juego, así que ningún método que capture desde
  el juego puede grabarlos; la generación de fotogramas del propio juego (DLSS / FSR frame generation) sí se
  graba. Al terminar una grabación el hook libera sus recursos de captura sin hacer esperar al juego por la
  GPU y quita sus parches de Direct3D 10/11/12 y OpenGL, así el juego corre intacto hasta que la próxima
  grabación los vuelve a poner. La DLL sigue cargada hasta que el juego se cierra (descargar código que un
  hilo del juego puede estar ejecutando podría colgarlo); en Direct3D 9 y Vulkan sigue en el camino pero no
  hace nada. Los juegos con anti-cheat se rechazan a propósito.

- **G-Sync / FreeSync / VRR**: con tasa fija (lo predeterminado) el vídeo se reproduce a una tasa
  constante, así que para la máxima fluidez elige unos fps que dividan la frecuencia del monitor; mientras
  el VRR varía el refresco, la sincronización usa el reloj normal. La *Tasa de fotogramas variable (VRR)*
  guarda en el archivo el tiempo real de cada fotograma, pero el reproductor lo muestra con el reloj de su
  propio monitor: solo uno en un monitor VRR puede reproducirlo tal cual, y algunos editores y
  reproductores web manejan mal estos archivos.

## Compilar desde el código fuente

Para desarrolladores. Necesita Visual Studio 2022 (o sus Build Tools) con el workload *Desarrollo para el
escritorio con C++*.

```bat
build.bat              :: compila 64 bits → build\OpenREC.exe (para ejecutar y probar)
build.bat x86          :: compila 32 bits → build-x86\OpenREC.exe
build.bat clean debug  :: las opciones se pueden combinar (clean = desde cero)
build.bat release      :: x64 + x86 desde cero + zips para compartir → dist\OpenREC-<versión>-win-x64.zip / -win-x86.zip
build.bat release x64  :: solo una arquitectura
```

`build.bat` localiza Visual Studio 2022 con `vswhere` (y te dice qué workload falta), usa su CMake o
instala uno con `winget`, descarga las versiones fijadas de Dear ImGui, Vulkan-Headers, Detours y Aften en `third_party\` (el
archivo de Aften se comprueba con su SHA-256) y compila con
CMake + Ninja (o con el generador *Visual Studio 17 2022* si no hay Ninja). El CRT se enlaza estático.
`build.bat release` prepara cada arquitectura en `dist\` con los archivos de `packaging\` y las licencias, y la
comprime. La versión está en `src\version.h`.

## Software de terceros

- [Dear ImGui](https://github.com/ocornut/imgui): MIT.

- Módulos PawnIO `IntelMSR` y `AMDFamily17` © namazso: LGPL-2.1 o posterior, sin modificar; código fuente
  en [`third_party/pawnio`](third_party/pawnio).

- [Aften](https://aften.sourceforge.net) 0.0.8 (codificador A/52): LGPL-2.1, sin modificar, compilado
  como `aften.dll` aparte y sustituible; OpenREC solo añade una configuración de compilación y un stub
  SIMD vacío en [`third_party/aften-config`](third_party/aften-config).

- [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) 1.4.304 (cabeceras usadas por la capa de
  captura de juego): Apache-2.0 o MIT; se usa bajo MIT.

- [Microsoft Detours](https://github.com/microsoft/Detours) 4.0.1 (intercepta el Present de Direct3D 9 en el
  hook de captura de juego): MIT, sin modificar, enlazado estáticamente en el hook.

<div align="right"><a href="#descripción">Volver arriba ↑</a></div>

## Historial de cambios

### 1.0.1 — 2026-12-19

- Página **Recortar**: abre la última grabación (o un audio o vídeo importado) y recorta los dos extremos
  libremente, con forma de onda, zoom (botones, deslizador, rueda del ratón), desplazamiento con clic derecho,
  reproducción con la barra espaciadora, el vídeo a su tamaño y tasa de fotogramas originales, y *Guardar recorte*.
- **Formatos**: contenedores MKV, MOV, AVI y WebM y audio MP3 para vídeos, convertidos por el ffmpeg incluido.
  El audio sin pérdidas y el AC-3 conservan su códec cuando el contenedor lo permite.
- Opción de **inicio rápido de MP4**, activada por defecto.
- **Tasas de fotogramas**: tasas decimales (29,97, 59,94, 143,91…) en el campo escrito y en los presets; los
  deslizadores se mueven en números enteros.
- **Campos numéricos**: los ajustes enteros vuelven a aceptar solo enteros, con sus botones − y +; los valores
  reales (tasa de fotogramas, dB) conservan los decimales.
- **Valores predeterminados**: salida 1080p, 60 fps, AAC estéreo a 192 kbit/s, bitrate de vídeo de 16 Mbit/s (antes 40).
- **Benchmark**: recomienda solo H.264 (8 bits) y AAC; un dispositivo 7.1 graba en 5.1.
- **Correcciones**: un doble clic vuelve a restablecer un deslizador; los nombres de códec de la lista de
  codificadores se leen en una línea; varios cortes de texto con escalas altas de la interfaz.
- **Idiomas**: los mensajes de estado de la grabación, los errores de captura, codificador y decodificador, y
  las etiquetas de los overlays de teclas y métricas ahora aparecen en español cuando la interfaz está en
  español (antes estaban solo en inglés). Los nombres técnicos se mantienen tal cual.
