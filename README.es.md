# lego-harry-potter-collection-tweaks

> **Hecho con IA.** Todo lo técnico de este repositorio lo hizo Claude, el asistente de IA de Anthropic: la
> ingeniería inversa, el código y la documentación. Trabajamos juntos sobre el juego en vivo: yo probé cada paso y
> decidí cómo tenía que quedar, y el resultado es el que buscaba. No revisé el código en detalle; soy programador,
> pero no especialista en bajo nivel/x86 ni en modding de juegos. Por eso dejé aquí todo lo necesario para comprobar,
> recompilar o mejorar el trabajo, por si alguien con esa experiencia quiere revisarlo o llevarlo más lejos. Ver
> [docs/RESEARCH.md](docs/RESEARCH.md) (en inglés).

[English](README.md) · **Español**

**lego-harry-potter-collection-tweaks** es un mod para **LEGO Harry Potter Collection** (PC, la versión con DirectX 12). Quita los
**tirones** que el juego tiene la primera vez que pasas por cada lugar y mientras carga zonas nuevas, y permite jugar
a más de 60 FPS.

> **Por ahora solo está probado en Years 1-4.** La colección incluye dos juegos y la idea es cubrir los dos, pero
> **Years 5-7 todavía no se ha probado**. Es lo siguiente.

Para el juego original de 2011 hay un mod aparte:
[lego-harry-potter-years-5-7-tweaks](https://github.com/MathiusSolis/lego-harry-potter-years-5-7-tweaks).

## Qué corrige

### Tirones (stuttering)

> [!NOTE]
> **Los tirones no tienen que ver con la tasa de FPS en sí**, sino con cómo trabaja el juego por dentro: prepara los
> shaders justo cuando va a dibujar, y pide memoria al driver mientras dibuja. Eso es lo que corrige el mod. Juegues a
> 60, a 200 o a 400 FPS, ocurren igual; solo que mientras más alta es la tasa, más se notan.
>
> Probado entre 60 y 144 FPS. A tasas mayores debería funcionar igual, siempre que el juego las soporte: no conocemos
> un límite documentado, y si alguna tasa muy alta da problemas, dependerá del juego y no de esta corrección.

> [!TIP]
> **Deja desactivada la sincronización vertical del juego.** En este juego está mal resuelta: al activarla, los FPS
> siguen marcando lo mismo, pero el ritmo se vuelve disparejo. Unos fotogramas duran el doble y el siguiente casi
> nada, y eso se ve como tirones. El mod no lo corrige.
>
> La sincronización que traen los juegos muchas veces no está bien resuelta, y suele ser mejor que se encargue algo
> externo:
>
> - **Linux:** normalmente el propio escritorio ya sincroniza la imagen, así que basta con desactivar la del juego.
>   Así se probó (Proton, Hyprland): fluido y sin cortes.
> - **Windows:** puedes probar con la sincronización del panel de control de tu tarjeta de video o con otro programa
>   externo. El mod todavía no se ha probado en Windows.
>
> Es una recomendación, no una regla: depende del equipo, de la pantalla y de la tasa de FPS, y puede que a ti te
> funcione bien o que no lo notes.

#### Tirones la primera vez que pasas por un lugar

La primera vez que el juego dibuja algo, la tarjeta de video necesita sus shaders compilados para esa forma exacta de
dibujarlo. El juego los pide justo cuando va a dibujar, así que **la imagen se detiene hasta que están listos**, unos
18 ms cada vez en el equipo de prueba.

Mientras más alta es la tasa de FPS, menos dura cada fotograma y más se nota esa espera. Por ejemplo, a 60 FPS un
fotograma dura 16,7 ms; a 120, solo 8,3, y la misma espera hace perder más de dos.

El mod hace dos cosas:
- **Se adelanta.** El juego carga los shaders de una zona varios segundos antes de usarlos. El mod los prepara en segundo
  plano en ese momento, así que casi siempre están listos cuando llegas.
- **No detiene la imagen.** Si algo todavía no está listo, se dibuja apenas lo esté. Un objeto puede aparecer un instante
  después, pero no hay tirón.

No necesita que nadie haya jugado antes ni descarga nada.

#### Tirones mientras el juego carga una zona

Por cada textura que carga, el juego le pide al driver un bloque de memoria, lo usa una vez y lo devuelve. Con los
bloques grandes el driver demora entre 10 y 20 ms, y el dibujo tiene que esperar. Esto pasa **todas las veces** que
cruzas el lugar, no solo la primera.

El mod guarda esos bloques y los vuelve a usar.

#### Resultados

Medido a 120 FPS en Linux (Proton, NVIDIA RTX 4050 Laptop), en el primer nivel de Years 1-4:

| Primera vez, sin shaders guardados | Juego original | Con el mod |
|---|---|---|
| Preparar los shaders de un objeto (mediana) | 18 ms, deteniendo la imagen | en segundo plano |
| Espera hasta poder dibujar el objeto (mediana) | 18 ms | 1,6 ms |

| Con los shaders ya guardados | Sin reutilizar memoria | Reutilizándola |
|---|---|---|
| Fotogramas de más de 15 ms, por minuto | 2,2 | 0,7 |
| Fotograma más lento | 31 ms | 17 ms |

Todavía puede aparecer algún tirón pequeño, sobre todo al entrar a un nivel.

### Límite de 60 FPS

El juego viene limitado a 60 FPS. El mod quita ese límite en **Years 1-4**: por defecto usa la tasa de refresco de tu
pantalla, y también puedes elegir un número (ver `FrameRate` en
[Configuración](#configuración-legoharrypottercollectiontweaksini)).

La sincronización vertical del juego no cambia este límite, pero conviene dejarla desactivada (ver el aviso en
[Tirones](#tirones-stuttering)).

Probado a 120 y a 144 FPS.

## Consejo: tirones con MangoHud

En Linux con una tarjeta NVIDIA, **el propio MangoHud puede causar tirones** en este juego: le pide datos al driver
varias veces por segundo y el dibujo tiene que esperar. En el equipo de prueba, los fotogramas de más de 15 ms bajaron de
8 a 1 por minuto solo con no usarlo. Si ves tirones que siempre se repiten en el mismo lugar, prueba primero sin él.

## Próximamente

- **Years 5-7.**
- Corrección para pantallas panorámicas (de 16:9 a 32:9): ajustar la imagen, el HUD y detalles como los studs, que se
  encogen al recogerlos.
- Apuntar con el teclado, sin necesitar un mouse.
- Las opciones de video en el menú de pausa, para no tener que salir a la pantalla de título cada vez que quieras
  cambiar algo.
- Un ajuste del **campo de visión (FOV)** de la cámara. En pantallas muy panorámicas el juego puede sentirse como
  con zoom; el ajuste de FOV aleja un poco la cámara para que veas más a tu alrededor.

## Versiones de las tiendas

Está probado con la versión de **Steam**, que por lo que sabemos es la única tienda donde está la Collection en PC.
Este es el ejecutable exacto:

| | |
|---|---|
| Archivo | `Years 1-4/harry1.exe`, 21.693.008 bytes |
| Compilado | 30 de septiembre de 2024 (marca de tiempo PE `0x66FAA972`) |
| SHA-256 | `8463776bb720fe5ef3040a3dcd5fd23c5e8e1d04501f9975af9d20378ddabcf1` |

Si más adelante sale en otra tienda, en teoría el mod debería funcionar igual, siempre que el juego tenga el mismo
código. El mod **no usa posiciones fijas del ejecutable**: al arrancar busca las partes del juego que necesita por sus
nombres internos y comprueba que su código sea el esperado. Si algo no coincide, no lo toca y el registro lo indica.
Lo mismo vale si algún día llegasen actualizaciones del juego.

## Instalación

Por ahora no hay releases para descargar: hay que compilarlo (ver
[Compilar desde el código fuente](#compilar-desde-el-código-fuente)). Más adelante se publicarán releases listas para
usar.

Requisitos:
- La versión de **Steam** de LEGO Harry Potter Collection.
- Un cargador de ASI: [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), compilación **x64**,
  renombrado a **`xinput1_4.dll`**.

Pasos:
1. Copia `xinput1_4.dll`, `LegoHarryPotterCollectionTweaks.asi` y `LegoHarryPotterCollectionTweaks.ini` a la carpeta
   `Years 1-4` del juego, junto a `harry1.exe`.
2. **Linux / Steam Deck (Proton):** Wine solo usa un `xinput1_4.dll` propio si se lo indicas. Agrega esto a las opciones
   de lanzamiento del juego en Steam:
   ```
   WINEDLLOVERRIDES="xinput1_4=n,b" %command%
   ```
3. Inicia el juego. Junto al `.asi` aparece `LegoHarryPotterCollectionTweaks.log`, que debería incluir:
   ```
   LegoHarryPotterCollectionTweaks 0.1
   Pipelines: also prepared when the shaders are loaded
   Pipelines: created in the background
   Frame rate: up to 144.000 fps (found at exe+0x4FE887)
   Upload memory: reused
   ```

Para desinstalarlo, borra `LegoHarryPotterCollectionTweaks.asi`.

## Configuración (`LegoHarryPotterCollectionTweaks.ini`)

```ini
[LegoHarryPotterCollectionTweaks]
FrameRate = 0
AsyncPipelines = on
PreparePipelines = on
WaitMs = 1
ReuseUploadMemory = on

[Debug]
LogPipelines = off
```

| Clave | Significado |
|---|---|
| `FrameRate` | Límite de FPS, solo en Years 1-4. `0` (por defecto): la tasa de refresco de tu pantalla. Mayor que 0: ese número, con decimales si quieres (`60`, `100`, `119.95`). Con `60`, como el juego original. |
| `AsyncPipelines` | `on` (por defecto): los shaders se preparan en segundo plano y la imagen no se detiene. `off`: como el juego original. |
| `PreparePipelines` | `on` (por defecto): además se preparan por adelantado, cuando el juego los carga. Necesita `AsyncPipelines`. |
| `WaitMs` | Milisegundos que el juego espera por algo que está casi listo antes de dejarlo para un instante después. |
| `ReuseUploadMemory` | `on` (por defecto): la memoria para cargar texturas se reutiliza. Ocupa hasta 192 MB. `off`: como el juego original. |
| `LogPipelines` | `on`: escribe cada paso en el registro, con los FPS y la memoria en uso. Solo para investigar problemas. |

## Compilar desde el código fuente

En Arch / CachyOS:

```sh
sudo pacman -S mingw-w64-gcc
make          # genera LegoHarryPotterCollectionTweaks.asi
```

En otros sistemas sirve cualquier toolchain MinGW-w64 de 64 bits (`x86_64-w64-mingw32-gcc`).

## Cómo funciona (versión corta)

- Los `.asi` son DLL de Windows normales con otra extensión. El juego carga el cargador de ASI (`xinput1_4.dll`) como si
  fuera la biblioteca de los controles, y el cargador carga todos los `.asi` de la carpeta.
- El mod reemplaza algunas entradas de las tablas con las que el juego llama a sus propias clases gráficas y a
  DirectX 12. Del código del juego solo cambia una instrucción, la que lee el límite de 1/60 de segundo por fotograma.
- El juego ya sabe darse cuenta de que un pipeline (los shaders más la forma de dibujar) no está listo; el mod aprovecha
  eso y se salta lo que todavía no se puede dibujar.

La historia completa está en [docs/RESEARCH.md](docs/RESEARCH.md) (en inglés).

## Errores y colaboración

Si encuentras un error, algo que no funciona bien o un problema nuevo del juego, por ejemplo a tasas de FPS altas, abre
un [issue](https://github.com/MathiusSolis/lego-harry-potter-collection-tweaks/issues) en este repositorio. Ayuda mucho que indiques:
- en qué nivel y en qué momento ocurre;
- a cuántos FPS juegas, y si es en Windows o Linux;
- si también pasa sin el mod;
- el archivo de registro del mod (`LegoHarryPotterCollectionTweaks.log`).

Si quieres corregirlo tú, las pull requests son bienvenidas. La idea es reunir las mejoras aquí, para que les sirvan a
todos.

## Relacionado

El mismo tipo de correcciones para otros juegos LEGO:
- LEGO Star Wars (2005): [lsw-tweaks](https://github.com/MathiusSolis/lsw-tweaks).
- LEGO Star Wars II: [trilogy-tweaks](https://github.com/MathiusSolis/trilogy-tweaks).
- LEGO Star Wars: The Complete Saga: [complete-tweaks](https://github.com/MathiusSolis/complete-tweaks).
- LEGO Pirates of the Caribbean: [pirates-tweaks](https://github.com/MathiusSolis/pirates-tweaks).
- LEGO Indiana Jones: The Original Adventures: [indy-tweaks](https://github.com/MathiusSolis/indy-tweaks).
- LEGO Indiana Jones 2: The Adventure Continues: [indy-adventures-tweaks](https://github.com/MathiusSolis/indy-adventures-tweaks).
- LEGO Batman 2: DC Super Heroes: [lego-batman2-tweaks](https://github.com/MathiusSolis/lego-batman2-tweaks).
- The LEGO Movie Videogame: [lego-movie-tweaks](https://github.com/MathiusSolis/lego-movie-tweaks).
- LEGO Jurassic World: [lego-jurassic-world-tweaks](https://github.com/MathiusSolis/lego-jurassic-world-tweaks).
- LEGO Marvel's Avengers: [lego-marvel-avengers-tweaks](https://github.com/MathiusSolis/lego-marvel-avengers-tweaks).
- LEGO Marvel Super Heroes: [lego-marvel-super-heroes-tweaks](https://github.com/MathiusSolis/lego-marvel-super-heroes-tweaks).
- LEGO Harry Potter: Years 5-7: [lego-harry-potter-years-5-7-tweaks](https://github.com/MathiusSolis/lego-harry-potter-years-5-7-tweaks).

## Créditos

- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), de ThirteenAG.
- Herramientas: capstone, pefile, GNU binutils / MinGW-w64.

## Licencia

GPL-3.0-only, ver [LICENSE](LICENSE). LEGO, Harry Potter y el juego pertenecen a sus respectivos dueños. Este
repositorio no contiene archivos del juego.
