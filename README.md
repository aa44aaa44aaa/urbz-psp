# Los Urbz: Sims en la Ciudad — Port Nativo para PSP (480×272 · 60 FPS)

Reimplementación portable en **C++17** del motor de ***The Urbz: Sims in the City* (GBA, Griptonite Games / EA, 2004)** diseñada para correr de forma nativa en **PlayStation Portable (PSP-1000 / 2000 / 3000 / Go / Street)** en **widescreen 480×272 a 60 FPS** con audio hardware `sceAudio`, además de incluir una build de vista previa para **Windows** (`urbz_pc.exe`, cero DLLs externas).

> **Aviso legal:** Este repositorio **no incluye ninguna ROM ni ningún archivo con copyright**. Todos los gráficos, mapas, colisiones, fuentes, retratos, textos y música se extraen localmente desde tu propia copia legal del cartucho `THE URBZ AGB [BOCE]` mediante `tools/extract_rom.py`.

---

## Capturas (480×272 nativo · 100% assets reales de la ROM)

| Pantalla de Título (Español oficial) | Crear-un-Urb (Paleta viva en tiempo real) |
| :---: | :---: |
| ![Título](docs/screenshots/01_title.png) | ![Crear-un-Urb](docs/screenshots/02_create_a_bod.png) |

| Apartamento de Urbania (Room 19) | Torre King - Vestíbulo + Retrato 3D (Room 45) |
| :---: | :---: |
| ![Apartamento](docs/screenshots/03_apartment.png) | ![Torre King Vestíbulo](docs/screenshots/04_king_tower_lobby.png) |

| Torre King - Azotea + Papá Ricachón (Room 0) | Plaza de Urbania (Room 16) |
| :---: | :---: |
| ![Torre King Azotea](docs/screenshots/05_king_tower_rooftop.png) | ![Plaza de Urbania](docs/screenshots/06_urbania_plaza.png) |

| SimQuarter - Glasstown + Abuela Hattie (Room 13) | Pantano del Bayou (Room 1) |
| :---: | :---: |
| ![SimQuarter](docs/screenshots/07_simquarter.png) | ![Bayou](docs/screenshots/08_bayou.png) |

---

## Características implementadas

- **100% Estética y Datos Reales de la ROM `BOCE`:**
  - **Descompresor propietario `0x60` de Griptonite** (desensamblado directamente desde `0x02EC..0x0614`) + soporte LZ77 (`0x10`), RLE (`0x30`) y filtro delta acumulado de 16 bits (`0x80`).
  - **10 Escenarios reales jugables** extraídos de la tabla maestra de 52 habitaciones (`0x073568`) con carga dinámica bajo demanda (1 mapa en RAM a la vez para correr holgadamente incluso en PSP-1000 de 32 MB):
    1. *Apartamento de Urbania* (Room 19)
    2. *Torre King - Vestíbulo* (Room 45)
    3. *Torre King - Azotea* (Room 0)
    4. *Plaza de Urbania* (Room 16)
    5. *Oficina de Papá Ricachón* (Room 18)
    6. *Comisaría y Cárcel* (Room 38)
    7. *Club de Urbania* (Room 24)
    8. *Piso Dúplex* (Room 20)
    9. *SimQuarter - Glasstown* (Room 13)
    10. *Pantano del Bayou* (Room 1)
  - **Profundidad real por capas (`Layer 0/1` + `Layer 2`):** barandillas de escaleras, farolas y vallas se dibujan delante del Urb igual que en la GBA.
  - **Colisiones reales de 8×8 píxeles (`r[12]` / `r[13]`):** física con deslizamiento suave a lo largo de muros isométricos y escaleras.
  - **20 Retratos 3D originales (`0x00F9`)** integrados en el sistema de diálogos con personajes icónicos (*Papá Ricachón, Darius, Lily Gates, Lincoln Broadsheet, Giusseppe Mezzoalto, Abuela Hattie, Roxanna Moxie, Ewan Watahmee, Misty Waters, Luthor, Fantasma Pritchard*).
  - **Música y SFX reales del motor Krawall (`0x144EC50` / `0x148F560`):** 3 pistas reales renderizadas desde los módulos S3M/XM originales + efectos de menú, Simoleons y voz Simlish, mezclados en tiempo real por `waveOut` (Windows) y `sceAudio` a 44100 Hz (PSP).
  - **3 Fuentes bitmap proporcionales reales de GBA (`0x072240`):** con sombra negra, acentos/ñ y el símbolo real `§` de Simoleon.
  - **Crear-un-Urb completo:** Chico/Chica, 4 tonos de piel, 4 peinados OAM reales por género, 6 colores de pelo y 6 estilos de ropa con recolorado indexado en tiempo real.
  - **HUD inferior original (`0x00E44EC`):** los 8 iconos de necesidades (*Hambre, Higiene, Energía, Social, Comodidad, Vejiga, Diversión, Habitación*), reloj, Simoleons, Plumbob verde giratorio (`0x0FE7D8`) y bocadillo `!` (`0x06E4C0`).
  - **Modo Compra (85 muebles reales)** con paletas originales dereferenciadas (`0x007A350`).
  - **Sistema de Guardado (`urbz_save.dat`):** persiste apariencia, ubicación, Simoleons, reloj, necesidades, relaciones y muebles comprados, con menú `Continuar / Nueva Partida` en la pantalla de título.

---

## Controles

| Acción | PSP Real | PC (Windows Preview) |
| :--- | :--- | :--- |
| Mover al Urb / Navegar menús | Stick analógico / Cruceta | `WASD` o Flechas |
| Interactuar / Aceptar / Hablar | `×` (Cruz) | `Espacio` o `Z` |
| Cancelar / Cerrar menú | `○` (Círculo) | `Esc` o `X` |
| Viajar entre las 10 zonas | `L` / `R` (o usar puertas) | `Q` / `E` (o usar puertas) |
| Alternar Widescreen 1× / Zoom GBA 2× | `SELECT` | `TAB` |
| Modo Compra (en Apartamento / Dúplex) | `△` (Triángulo) | `B` |
| Guardar partida / Empezar | `START` | `Enter` |

---

## Ingeniería Inversa — Mapa de Memoria ROM (`THE URBZ AGB` / `BOCE`)

Todo el extractor ([tools/extract_rom.py](tools/extract_rom.py)) se basa en direcciones verificadas directamente en el desensamblado ARM7/Thumb de la ROM de 32 MB (`33,554,432` bytes):

| Dirección ROM | Formato / Estructura | Contenido |
| :--- | :--- | :--- |
| `0x00002EC` | Código ARM (212 instrucciones) | Descompresor propietario `0x60` de Griptonite |
| `0x0031378` | Código Thumb | Cargador principal de habitaciones (`0x0500FC`..`0x050440`) |
| `0x0068A3C` | Código Thumb | Reproductor Krawall S3M/XM (`note = b0 >> 1`, `inst = b1 \| ((b0 & 1) << 8)`) |
| `0x0072240` | Tabla de 5 fuentes (`UFNT`) | Fuentes bitmap proporcionales 4bpp columna-mayor (9px, 10px, 16px) |
| `0x0073568` | 52 structs × `0x50` bytes | Tabla maestra de habitaciones (`L0/L1/L2` metatiles, tileset, paleta, colisión `r[12]`/`r[13]`) |
| `0x007A350` | 12 punteros a paletas BGR555 | Paletas naturales de los 86 muebles (`0x02DE5C8`..) |
| `0x008BC00` | Tabla de retratos (`0x00F9`/`0x00F8`) | 20 retratos 3D de NPCs (`112×104`, 8bpp) |
| `0x009A474` | Tabla OAM (stride `0x1E0`) | Sprites de personaje femenino (6 capas × 5 direcciones × animaciones) |
| `0x00A87D8` | Tabla OAM (stride `0x1E0`) | Sprites de personaje masculino (6 capas × 5 direcciones × animaciones) |
| `0x00B7D98` | Structs OAM de Título | 4 graffitis, estática TV (`0x0B7DF8`) y logos EN/ES (`0x0B7EB8`/`0x0B7F08`) |
| `0x00B85A4` | Paleta 256 colores BGR555 | Paleta base de distrito (fallback para índices `0x03FF`) |
| `0x00E44EC` | Pantalla `0x0078` (`30×4` tiles) | Barra HUD inferior morada con los 8 iconos originales |
| `0x144EC50` | 510 punteros `Sample*` | Banco completo PCM de Krawall (instrumentos, SFX y voces Simlish) |
| `0x1483CE0` | 768 × `u32` | Tabla lineal exacta de frecuencias Krawall (`note 48 = 8363 Hz`) |
| `0x14866C0` | 86 punteros a structs `0x50` | Catálogo de muebles OAM |
| `0x148F560` | Tabla de módulos Krawall | 17 canciones originales del juego (Title, Urbania, Chill, Jazz, etc.) |
| `0x148F794` | 6 bancos Huffman (`en,nl,fr,de,it,es`) | 6.910 cadenas de texto por idioma con mapeo completo español |
| `0x1E8516C` | Pantalla `0x007A` (`32×32` tiles) | Fondo azul animado de siluetas de Crear-un-Urb |
| `0x1EA75C4` | Pantalla `0x0078` (`36×20` tiles) | Marco morado exacto de Crear-un-Urb |
| `0x1ECB748` | Pantalla `0x0079` (`30×20` tiles) | Fondo de pantalla de título (muro de ladrillo, acera y valla) |

---

## Cómo compilar y jugar

### 1. Extraer los assets desde tu propia ROM GBA
Requisitos: Python 3.10+ y Pillow (`pip install pillow`).

```bash
python tools/extract_rom.py "ruta/a/Urbz, The - Sims in the City (USA, Europe) (En,Fr,De,Es,It,Nl).gba"
```

Esto genera toda la carpeta optimizada `assets/psp_pack/` (mapas `.urmap`, sprites `.u8tx`/`.utex`, fuentes `.ufnt`, retratos, textos `.ustr` y música `.upcm`).

### 2. Compilar y jugar en Windows (vista previa 480×272)
```bat
build_win.bat
urbz_pc.exe
```

### 3. Compilar `EBOOT.PBP` nativo para PSP real (WSL Ubuntu / Linux)
```bash
bash build_psp.sh
```
El script descarga automáticamente `pspdev` oficial, compila con `psp-g++` (`GCC 15`, MIPS Allegrex), empaqueta `EBOOT.PBP` con `ICON0.PNG` y `PIC1.PNG` (y `MEMSIZE=1`) y deja lista la carpeta `dist_psp/URBZ_PSP/`.

### 4. Instalar en tu PSP real
1. Conecta la PSP por USB (o inserta la Memory Stick / microSD).
2. Copia la carpeta completa `dist_psp/URBZ_PSP` dentro de:
   ```
   ms0:/PSP/GAME/URBZ_PSP/
   ├── EBOOT.PBP
   └── assets/
       └── psp_pack/
   ```
3. En el menú XMB de tu PSP (con CFW PRO / ARK-4 / LME), entra en **Juego → Memory Stick → Los Urbz: Sims en la Ciudad**.

### Compilación automática en GitHub Actions
Cada `push` compila automáticamente tanto `EBOOT.PBP` (PSP) como `urbz_pc.exe` (Windows) mediante [.github/workflows/build.yml](.github/workflows/build.yml) y los publica como **Artifacts** descargables en la pestaña *Actions*.

---

## Hoja de ruta hacia la similitud máxima (OpenUrbz)

- [x] Descompresión `0x60` / `0x80` y extracción de las 52 habitaciones reales + colisiones 8×8
- [x] Pantallas reales de Título, Crear-un-Urb, HUD 8 necesidades y fuentes GBA
- [x] 20 retratos 3D de NPCs + diálogos + sistema de guardado
- [x] Motor de audio Krawall real (música y SFX nativos en PC y PSP)
- [x] Compilación nativa `EBOOT.PBP` para PSP real + CI en GitHub Actions
- [ ] Decodificar triggers/puertas/spawns reales de `r[16]` (`+0x40`) para conectar automáticamente las 52 habitaciones
- [ ] Extraer las 17 canciones Krawall completas y reproductor tracker nativo ligero en C++
- [ ] Decompilación selectiva de la lógica de misiones, 4 grupos de reputación (*Empollones, Artistas, Ricos, Callejeros*) y horarios de NPCs
- [ ] Minijuegos de trabajo (*Limpiacristales, Mago de la Comida, Motos, Comedia*) y tiendas con catálogo real de la ROM
