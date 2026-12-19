OpenREC - portable release
==========================

English
-------
1. Extract the whole folder anywhere you can write to (Desktop, Documents, a USB drive...).
2. Run OpenREC.exe. No installation, no administrator rights, no runtime needed.
3. On first start OpenREC lists your hardware and offers a short benchmark that picks the best
   encoder and settings. You can skip it and run it later from Hardware.

Recordings go to Videos\OpenREC by default (Record -> Save -> Output folder).
Settings are kept in settings.ini next to OpenREC.exe (delete OpenREC.portable to use %APPDATA%).
To update, replace OpenREC.exe and the DLLs; settings.ini is kept.
To uninstall, delete the folder.

Optional: CPU temperature and power need the free PawnIO driver (pawnio.eu); OpenREC offers it
under Hardware -> CPU sensors. Third-party licences are in the "licenses" folder.
aften.dll is the free AC-3 encoder Aften (LGPL-2.1, aften.sourceforge.net) used for multichannel
AC-3 recording and export; you may replace it with your own build of Aften 0.0.8.

Español
-------
1. Extrae la carpeta completa en cualquier sitio donde puedas escribir (Escritorio, Documentos, un USB...).
2. Ejecuta OpenREC.exe. Sin instalación, sin permisos de administrador y sin runtimes.
3. En el primer inicio OpenREC muestra tu hardware y ofrece un benchmark corto que elige el mejor
   codificador y los ajustes. Puedes omitirlo y hacerlo después desde Hardware.

Las grabaciones van a Vídeos\OpenREC por defecto (Grabar -> Guardar -> Carpeta de salida).
Los ajustes se guardan en settings.ini junto a OpenREC.exe (borra OpenREC.portable para usar %APPDATA%).
Para actualizar, sustituye OpenREC.exe y las DLL; settings.ini se conserva.
Para desinstalar, borra la carpeta.

Opcional: la temperatura y el consumo de la CPU necesitan el driver gratuito PawnIO (pawnio.eu);
OpenREC lo ofrece en Hardware -> Sensores de CPU. Las licencias de terceros están en la carpeta "licenses".
aften.dll es el codificador AC-3 libre Aften (LGPL-2.1, aften.sourceforge.net) que se usa para grabar y
exportar AC-3 multicanal; puedes sustituirlo por tu propia compilación de Aften 0.0.8.

Note / Nota (1.0.1)
-------------------
ffmpeg.exe and ffplay.exe (GPL build, see licenses\ffmpeg-NOTICE.txt) are bundled next to OpenREC.exe: they
convert the MKV/MOV/AVI/WebM formats and MP3 audio, and play the Trim page. Keep them in the same folder.
ffmpeg.exe y ffplay.exe (build GPL, ver licenses\ffmpeg-NOTICE.txt) van junto a OpenREC.exe: convierten los
formatos MKV/MOV/AVI/WebM y el audio MP3, y reproducen la página Recortar. Mantenlos en la misma carpeta.
