# BloodyDesktop

Un escritorio para Windows escrito en [Blood](https://github.com/anomalyco/blood), pensado como reemplazo de `explorer.exe`.

Dibuja con GDI (sin GPU ni librería `ui`) para gastar poca memoria. La lógica está en Blood; `win/shell.c` solo crea la ventana y pinta.

## Qué hace

- Muestra el fondo de pantalla del monitor principal, detrás de las demás ventanas.
- Muestra los archivos de tu Escritorio y del Público con sus iconos.
- Doble clic (o `Enter`) abre.
- Selección como en Windows: recuadro con el ratón, `Ctrl`+clic, `Ctrl+A` o `Ctrl+E` para todo y `Esc` para quitarla.
- Arrastrar mueve todo lo seleccionado; los iconos que estorban pasan a las casillas que quedan libres.
- La cuadrícula ocupa todo el ancho y alto disponibles.
- Menú contextual (clic derecho, `Mayús+F10`) como el de Windows 11: Ver, Ordenar por, Actualizar, Pegar, Nuevo, ajustes, Terminal y, sobre un icono, Cortar, Copiar, Cambiar nombre, Eliminar, Abrir con, administrador, ubicación, ZIP, ruta y Propiedades.
- Cortar, copiar, pegar, renombrar y eliminar son botones en la parte del menú más cercana al puntero.
- **Deshacer** (Ctrl+Z) y **Rehacer** (Ctrl+Y) para eliminar, cambiar nombre, mover, copiar, crear y pegar accesos directos hechos desde BloodyDesktop.
- **Abrir con** lista las aplicaciones recomendadas para el tipo de archivo.
- **Extensiones de aplicaciones** agrupa las entradas de otros programas, clásicas y de Windows 11. Se cargan en un proceso aparte que se cierra después.
- Iconos especiales (Papelera, Este equipo, Red...) según tu configuración de Windows.
- La primera vez copia la distribución del escritorio de Windows; también está en **Ver > Copiar distribución de Windows**.
- Resalta el icono bajo el puntero.
- Atajos: `Ctrl+C`, `Ctrl+X`, `Ctrl+V`, `Ctrl+Mayús+C`, `Supr`, `Mayús+Supr`, `F2`, `F5`, `Alt+Enter`.
- Se actualiza solo cuando cambia el Escritorio.
- Del menú de Windows 11 faltan **Compartir**, **Anclar a Inicio** y **Deshacer**.
- Guarda las posiciones en `%APPDATA%\BloodyDesktop\positions.txt`.
- Barra de tareas en un programa aparte, `BloodyTaskbar.exe`: apps ancladas en Windows, apps abiertas con sus ventanas agrupadas, y reloj. Clic abre, cambia o minimiza. Al pasar el puntero muestra la vista previa de cada ventana, con su título y un botón para cerrarla. La primera vez que minimiza o cierra una app abierta como administrador, Windows pide permiso para un pequeño proceso que solo hace eso. Clic derecho: Administrador de tareas y Salir.

## Memoria

El fondo se decodifica una vez a `%LOCALAPPDATA%\BloodyDesktop\wallpaper.bin` y se lee desde ese archivo mapeado, sin ocupar memoria privada. La pantalla se repinta por trozos con un solo búfer pequeño. Para medir:

```powershell
Get-Process BloodyDesktop, BloodyTaskbar | Format-Table @{n='WorkingSet MB';e={$_.WorkingSet64/1MB}}, @{n='Privada MB';e={$_.PrivateMemorySize64/1MB}}
```

## Qué falta

Flecha de acceso directo, arrastrar archivos hacia o desde otras ventanas, menú Inicio, anclar/desanclar en la barra, bandeja del sistema, varios monitores.

## Compilar (en Windows 10/11 x86-64)

Necesitas Clang 16 o posterior con `lld-link`, Visual Studio Build Tools (C++ y SDK de Windows) y Blood 0.0.30. Consulta la [guía de Blood para Windows](https://github.com/anomalyco/blood/blob/v0.0.30/docs/windows-bootstrap.md); el soporte de Windows es experimental.

```powershell
irm https://raw.githubusercontent.com/anomalyco/blood/v0.0.30/tools/install/install.ps1 -OutFile install.ps1
powershell -ExecutionPolicy Bypass -File install.ps1 -Version 0.0.30
# Abre una terminal nueva, dentro de este proyecto:
blood test
blood build bloodydesktop.main -o BloodyDesktop.exe
blood build bloodydesktop.taskbar.main -o BloodyTaskbar.exe
# o las dos con: powershell -ExecutionPolicy Bypass -File build.ps1
```

## Probar sin tocar nada

Ejecuta `.\BloodyDesktop.exe` con Explorer funcionando: tapa los iconos de Explorer y abre su barra encima de la de Windows. Ciérralo con clic derecho en la barra y **Salir de BloodyDesktop** (o `Ctrl+Q` en el escritorio).

## Usarlo como shell (solo cuando la prueba anterior funcione)

Esto cambia el shell **solo de tu usuario**. Ten antes a mano la forma de deshacerlo.

```powershell
$key = "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"
New-ItemProperty -Path $key -Name Shell -Value '"C:\ruta\completa\BloodyDesktop.exe"' -PropertyType String -Force
```

Cierra sesión y vuelve a entrar. Sin Explorer como shell no hay menú Inicio ni bandeja, y puede que los programas de inicio no arranquen.

**Deshacer:** pulsa `Ctrl+Shift+Esc`, elige *Ejecutar nueva tarea*, abre `powershell` y ejecuta:

```powershell
Remove-ItemProperty -Path "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon" -Name Shell
```

Después cierra sesión. Si la pantalla se queda vacía, ejecuta `explorer.exe` desde esa misma ventana de tareas.

## Organización

| Archivo | Contenido |
|---|---|
| `main.blood` | Carga de iconos, eventos y guardado de posiciones |
| `model.blood` | Lógica sin Windows (ordenar, colocar, intercambiar), probada en `model_tests.blood` |
| `menu.blood` | Opciones del menú contextual |
| `win32.blood`, `win/shell.c` | Ventana Win32: pintado, iconos, ratón y fondo |
| `taskbar.blood`, `win/taskbar.c` | Barra de tareas |
| `win/alpha.inc` | Corrección de transparencia de iconos |
| `win/apps.inc` | Lista "Abrir con" y comandos de aplicaciones empaquetadas |
| `win/history.inc` | Deshacer y rehacer |
| `win/menu.inc` | Dibujo del menú, extensiones y operaciones de archivos |
| `win/windows.inc` | Iconos especiales y distribución del escritorio de Windows |
