# Super Alloy Crush · R36S

![Super Alloy Crush · Dani](super-alloy-crush.webp)

**[Descargar super-alloy-crush-r36s.zip](https://github.com/Riosporteador124/super-alloy-crush-r36s/releases/download/r36s-2026-12-23/super-alloy-crush-r36s.zip)** · [Releases](https://github.com/Riosporteador124/super-alloy-crush-r36s/releases) · [SHA-256](SHA256SUMS.txt)

[Controles](#controles) · [Rendimiento](#rendimiento) · [Ayuda](#ayuda) · [Licencia MIT](LICENSE)

**Probado por Dani en dArkOSRE, dArkOSClone, dArkOSEN y ArkOSClone.**

Adquiere [Super Alloy Crush en Steam](https://store.steampowered.com/app/3092360/Super_Alloy_Crush/). Necesitas tu propia copia original. El ZIP del adaptador no incluye el juego.

**Versión requerida** · Windows b25114833 · Unity 2022.3.12f1 Mono

> **Antes de empezar** · Guarda los originales en tu PC. Tras verificar la instalación, la consola elimina los archivos usados de gamedata. Conserva superalloy-pc/saves/ para proteger tus partidas.

## Código del adaptador

[Explorar el código en GitHub](src/) · [Super Alloy Crush PC.sh](src/Super%20Alloy%20Crush%20PC.sh)

El port incluye la preparación de datos de Unity, la integración del mando virtual y las rutinas de audio y medición de FPS.

- [native-graphics.sh](src/superalloy-pc/compat/native-graphics.sh)
- [portcompat.sh](src/superalloy-pc/compat/portcompat.sh)
- [port_clocks.py](src/superalloy-pc/port_clocks.py)
- [preparar.py](src/superalloy-pc/preparar.py)
- [SuperAlloyLocal.cs](src/superalloy-pc/source/SuperAlloyLocal.cs)
- [superalloy_fps.c](src/superalloy-pc/source/superalloy_fps.c)
- [superalloy_input.inc](src/superalloy-pc/source/superalloy_input.inc)
- [portlibs.sh](src/superalloy-pc/compat/portlibs.sh)

La carpeta `src/` reúne los archivos de código disponibles en el paquete de distribución. Es una publicación parcial. Faltan componentes para recompilar el port completo desde cero. Para jugar, descarga el ZIP de [Releases](https://github.com/Riosporteador124/super-alloy-crush-r36s/releases/latest) y usa tu propia copia del juego.

## Instalación

1. Extrae super-alloy-crush-r36s.zip en ports/ de la microSD. Deja Super Alloy Crush PC.sh junto a superalloy-pc/.
2. En ports/superalloy-pc/gamedata/ coloca los datos de tu copia original. Copia Super Alloy Crush_Data y MonoBleedingEdge/etc. También puedes copiar MonoBleedingEdge completa.
3. Reserva 3,5 GiB adicionales. Conecta la consola a Internet para obtener los módulos oficiales de Unity durante el primer inicio.
4. Abre Ports → Super Alloy Crush PC y espera a que termine la preparación. Si la cancelas, abre el port de nuevo para continuar.

### Preparación sin conexión

Coloca en `gamedata/` los dos instaladores oficiales de Unity de esta versión antes de abrir el port.

- `UnitySetup-Android-Support-for-Editor-2022.3.12f1.exe`
- `UnitySetup64-2022.3.12f1.exe`

### Comprobación de archivos

Copia las carpetas completas. Estas rutas sirven para comprobar que quedaron en el lugar correcto.

- `ports/superalloy-pc/gamedata/Super Alloy Crush_Data/Managed/Assembly-CSharp.dll`
- `ports/superalloy-pc/gamedata/MonoBleedingEdge/etc/mono/config`

## Controles

El port presenta un mando de Xbox a Unity. Las posiciones de la tabla sirven para leer los iconos de pantalla. El juego decide qué acción corresponde a cada botón.

| Control | Acción |
| --- | --- |
| Cruceta o stick izquierdo | Mover al personaje y marcar direcciones para los ataques. |
| A / B de Xbox | Botón inferior / derecho del grupo frontal. |
| X / Y de Xbox | Botón izquierdo / superior del grupo frontal. |
| L1 / R1 | Equivalen a LB / RB. |
| L2 / R2 | Equivalen a LT / RT. |
| L3 | Pulsa el stick izquierdo para enviar la pulsación del mando. |
| R3 · pulsa el stick derecho | Mostrar u ocultar los FPS. El contador empieza oculto. |
| Select + Start | Cancelar la preparación o salir del juego. |

### Primeros movimientos con Kelly

1. En el prólogo, prueba dos pulsaciones rápidas en la misma dirección para hacer una carrera corta.
2. Pulsa salto una vez y vuelve a pulsarlo en el aire para practicar el doble salto.
3. Encadena disparos y cambia de dirección antes del siguiente ataque. Practica primero en el entrenamiento para reconocer los iconos de cada acción.

[Guía de movimientos de Super Alloy Crush](https://vulgarknight.com/super-alloy-crush-preview/)

## Rendimiento

Una vez preparado el juego, el arranque medido tardó unos 44 segundos en frío y 40 en caliente. La preparación inicial lleva tiempo adicional.

| Escena | FPS registrados |
| --- | --- |
| Pantalla de título | 53,6–60,6 |
| Entrenamiento de Kelly · 48 s | 59,6–60,6 |
| Nave S.A.R. y primera fase | 55,1–60,96 |

## Cómo se adaptó

El adaptador convierte los shaders a OpenGL ES 3 y prepara los componentes de Unity y Mono. Ajusta el renderizado al panel y utiliza FMOD para el audio.

El adaptador usa texturas ASTC 6×6. Unity Input System recibe un mando virtual para evitar que la misma consola aparezca como un segundo jugador.

## Ayuda

### ¿Cómo conservo mis partidas?

Antes de actualizar, copia ports/superalloy-pc/saves/ al PC. Conserva esa carpeta al instalar una versión nueva.

### ¿Por qué desaparecieron los originales?

Si gamedata queda vacía después de una preparación correcta, abre el juego desde Ports. Solo necesitas volver a copiar los originales para reinstalar.

### ¿Qué reviso si falla la preparación?

Si se queda en el arranque, espera a que termine la carga. Si vuelve a Ports, comprueba que copiaste el directorio Managed y la configuración de Mono de la misma compilación b25114833.

### ¿Dónde encuentro el registro?

Si regresa al menú, revisa ports/superalloy-pc/log.txt antes de volver a abrirlo. Compara la versión con superalloy-pc/VERSION REQUERIDA.txt. Al informar de un error, indica tu sistema, en qué paso ocurrió y el último mensaje del registro.

## Licencia

La [licencia MIT](LICENSE) cubre el código original y la documentación de Dani. El juego, sus recursos, las marcas y los componentes de terceros conservan sus propias condiciones.
