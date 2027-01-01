# BloodyDesktop

Un escritorio para Windows escrito en [Blood](https://github.com/anomalyco/blood), pensado como reemplazo de `explorer.exe`.

**Estado: primer prototipo. Todavía no se ha ejecutado en Windows.** En Linux pasa `blood check`, `blood lint` y las pruebas de la lógica, genera el código intermedio para Windows, y `win/shell.c` compila con MinGW. Falta compilarlo con las herramientas de Windows, enlazarlo y verlo en pantalla.

## Qué hace

- Dibuja el fondo de pantalla actual en el monitor principal, detrás de las demás ventanas.
- Muestra los archivos de tu Escritorio y del Escritorio público. Un clic los abre.
- Tiene una barra mínima: Explorador, Tareas, Actualizar, Salir y reloj.

## Qué falta

Iconos reales de cada archivo, menú contextual, arrastrar y soltar, menú Inicio, lista de ventanas abiertas, bandeja del sistema, varios monitores y actualización automática al cambiar el Escritorio (usa **Actualizar**).

## Compilar (en Windows 10/11 x86-64)

Necesitas Clang 16 o posterior con `lld-link`, Visual Studio Build Tools (C++ y SDK de Windows) y Blood 0.0.30. Consulta la [guía de Blood para Windows](https://github.com/anomalyco/blood/blob/v0.0.30/docs/windows-bootstrap.md); el soporte de Windows es experimental.

```powershell
irm https://raw.githubusercontent.com/anomalyco/blood/v0.0.30/tools/install/install.ps1 -OutFile install.ps1
powershell -ExecutionPolicy Bypass -File install.ps1 -Version 0.0.30
# Abre una terminal nueva, dentro de este proyecto:
blood test
blood build bloodydesktop.main -o BloodyDesktop.exe
```

## Probar sin tocar nada

Ejecuta `.\BloodyDesktop.exe` con Explorer funcionando: tapa los iconos de Explorer y deja su barra de tareas. Ciérralo con **Salir**.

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
| `main.blood` | Ventana, dibujo y eventos |
| `model.blood` | Lógica sin Windows (filtrar, ordenar, columnas) y sus pruebas en `model_tests.blood` |
| `win32.blood`, `win/shell.c` | Las pocas llamadas Win32 que Blood no ofrece |
