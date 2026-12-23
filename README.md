# Super Alloy Crush · R36S

![Super Alloy Crush · Dani](super-alloy-crush.webp)

**[Descargar super-alloy-crush-r36s.zip](https://github.com/Riosporteador124/super-alloy-crush-r36s/releases/download/r36s-2026-12-23/super-alloy-crush-r36s.zip)** · [Releases](https://github.com/Riosporteador124/super-alloy-crush-r36s/releases) · [SHA-256](SHA256SUMS.txt)

**Probado por Dani en dArkOSRE, dArkOSClone, dArkOSEN y ArkOSClone.**

Adquiere [Super Alloy Crush en Steam](https://store.steampowered.com/app/3092360/Super_Alloy_Crush/). Necesitas tu propia copia original. El ZIP del adaptador no incluye el juego.

**Versión requerida** · Windows b25114833 · Unity 2022.3.12f1 Mono

> **Antes de empezar** · Guarda los originales en tu PC. Tras verificar la instalación, la consola elimina los archivos usados de gamedata. Conserva superalloy-pc/saves/ para proteger tus partidas.

## Instalación

1. Extrae super-alloy-crush-r36s.zip en ports/ de la microSD. Deja Super Alloy Crush PC.sh junto a superalloy-pc/.
2. En ports/superalloy-pc/gamedata/ coloca los datos de tu copia original. Copia Super Alloy Crush_Data y MonoBleedingEdge/etc. También puedes copiar MonoBleedingEdge completa.
3. Reserva 3,5 GiB adicionales. Conecta la consola a Internet para obtener los módulos oficiales de Unity durante el primer inicio.
4. Abre Ports → Super Alloy Crush PC y espera a que termine la preparación. Si la cancelas, abre el port de nuevo para continuar.

### Preparación sin conexión

Coloca en `gamedata/` los dos instaladores oficiales de Unity de esta versión antes de abrir el port.

- `UnitySetup-Android-Support-for-Editor-2022.3.12f1.exe`
- `UnitySetup64-2022.3.12f1.exe`

## Controles

- R3 muestra u oculta los FPS.
- Select + Start cancela la preparación o sale del juego.

## Cómo se adaptó

El adaptador convierte los shaders a OpenGL ES 3 y prepara los componentes de Unity y Mono. Ajusta el renderizado al panel y utiliza FMOD para el audio.

## Rendimiento

Prólogo con Kelly, 59,6–60,6 FPS. Nave S.A.R. y primera fase, 55,1–61 FPS.

## Si no arranca

Revisa la versión de PC, el espacio disponible y los nombres de archivo en `superalloy-pc/VERSION REQUERIDA.txt`. Para reinstalar, vuelve a copiar los originales desde el PC.
