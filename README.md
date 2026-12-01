# Pastillero Automático Programable

Firmware para un pastillero electrónico basado en **Arduino Nano (ATmega328P)** que permite programar hasta **4 recordatorios de medicamentos** por hora y días de la semana, con pantalla OLED, reloj en tiempo real (RTC) y alarma sonora.

> Esquemático de referencia realizado en [WokWi](https://wokwi.com/).

![Esquemático en WokWi](esquematico_wokwi.png)

---

## Características

- Hasta **4 medicamentos independientes**.
- Hora y minutos configurables por medicamento.
- Selección de **días de la semana** (`L M X J V S D`).
- Ajuste completo de **hora y fecha**.
- Persistencia en **EEPROM** (configuración y último aviso).
- **Alarma sonora** con buzzer y confirmación por botón.
- **Beep corto** al pulsar cualquier botón.
- Antirrebote por software y detección de **pulsación corta/larga**.
- **Auto-repetición** al mantener `+` / `-`.
- Pantalla principal con la **próxima toma**.
- **Reintento automático** si el RTC no responde al arrancar.
- **Migración automática** de la EEPROM del firmware anterior.

---

## Hardware

| Componente | Cantidad | Notas |
|---|---:|---|
| Arduino Nano (ATmega328P) | 1 | 5 V, 16 MHz |
| OLED SSD1306 128×64 I2C | 1 | Dirección I2C `0x3C` |
| RTC DS1307 o DS3231 | 1 | El esquemático usa DS1307 |
| Buzzer | 1 | Pasivo, controlado con `tone()` |
| Pulsadores | 3 | Configurados con `INPUT_PULLUP` |
| Protoboard y cables | — | — |

---

## Conexiones

| Arduino Nano | Componente |
|---|---|
| D2 | Botón DEC (`-`) |
| D3 | Botón INC (`+`) |
| D4 | Botón OK |
| D5 | Buzzer |
| A4 (SDA) | OLED SDA + RTC SDA |
| A5 (SCL) | OLED SCL + RTC SCL |
| 5V | OLED VCC + RTC VCC |
| GND | OLED GND + RTC GND + botones + buzzer |

> Los botones se conectan entre el pin digital y `GND`; el firmware usa `INPUT_PULLUP`.

### Nota sobre el RTC

El repositorio usa **`RTC_TYPE 1`** (DS3231). El esquemático de WokWi usa un **DS1307**, así que para simular con ese módulo debes cambiarlo a **`0`**:

| Módulo | Valor de `RTC_TYPE` |
|---|---|
| DS3231 (valor actual del repo) | `1` |
| DS1307 (esquemático WokWi) | `0` |

---

## Librerías

Instala desde el **Administrador de Librerías** de Arduino IDE:

- **U8g2** de Oliver Kraus.
- **RTClib** de Adafruit.
- `Wire` y `EEPROM` vienen incluidas con el core de Arduino AVR.

---

## Estructura del proyecto

```
pastillero_Automatico/
├── pastillero_Automatico.ino
├── esquematico_wokwi.png
├── LICENSE
├── README.md
└── .gitignore
```

---

## Compilación y carga

### Arduino IDE

1. Abre `pastillero_Automatico.ino`.
2. Selecciona **Tools → Board → Arduino AVR Boards → Arduino Nano**.
3. Selecciona el procesador:
   - **ATmega328P (Old Bootloader)** para la mayoría de clones.
   - **ATmega328P** para placas genuinas o con Optiboot.
4. Selecciona el puerto COM y pulsa **Upload**.

### arduino-cli

```bash
arduino-cli compile --fqbn arduino:avr:nano:cpu=atmega328old .
arduino-cli upload -p COM3 --fqbn arduino:avr:nano:cpu=atmega328old .
```

Cambia `COM3` por tu puerto.

---

## Configuración del firmware

En la parte superior del `.ino`:

| Macro | Valor por defecto | Descripción |
|---|---|---|
| `RTC_TYPE` | `1` | `0` = DS1307, `1` = DS3231 |
| `NUM_MEDICAMENTOS` | `4` | Cantidad de recordatorios |
| `DEBOUNCE_TIME` | `35` ms | Antirrebote |
| `LONG_PRESS_TIME` | `900` ms | Pulsación larga |
| `REPEAT_DELAY` | `600` ms | Espera antes de auto-repetir |
| `REPEAT_PERIOD` | `120` ms | Intervalo de auto-repetición |
| `DEBUG` | `0` | `1` activa mensajes por Serial |
| `USE_WATCHDOG` | `0` | `1` activa watchdog de 8 s |

También puedes bajar la velocidad I2C si tu módulo es inestable:

```cpp
Wire.setClock(400000);  // cambiar a 100000 si hay problemas
```

---

## Uso

### Pantalla principal

Muestra hora, fecha, próxima toma y la pista `Mant. OK: Menu`.

- **Pulsación larga de OK:** abre el menú.

### Menú principal

- `-` / `+`: mover selección.
- `OK`: entrar.
- Pulsación larga de `OK`: volver a inicio.

Opciones:

1. **Ajustar reloj** → hora → minuto → día → mes → año.
2. **Medicamentos** → elegir medicamento y editar.
3. **Probar buzzer** → comprueba el sonido.
4. **Salir**.

### Editar un medicamento

1. `-` / `+` para elegir `MED 1..4`, `OK` para editar.
2. Ajustar hora y minuto con `-` / `+`, `OK` para avanzar.
3. Activar/desactivar con `+` (ON) o `-` (OFF).
4. Elegir días: `-` / `+` mueve el cursor, `OK` marca/desmarca.
5. **Pulsación larga de OK** guarda en EEPROM y vuelve a la lista.

### Alarma

Cuando se cumple la hora y el día programados:

- El buzzer suena de forma intermitente.
- La pantalla muestra `ALARMA!`, el medicamento y la hora.
- `OK` confirma el aviso y detiene el sonido.
- Al confirmar, se vuelve a la pantalla donde estabas.

---

## Almacenamiento en EEPROM

| Dirección | Contenido |
|---|---|
| `0x00` | Configuración: magic `0xA522` + 4 medicamentos × 4 bytes |
| `0x40` | Estado: magic `0x5A5A` + último aviso por medicamento |

- El firmware migra automáticamente el formato anterior (`0xA521`) y activa todos los días.
- Se usa `EEPROM.update()` para reducir el desgaste.

---

## Simulación en WokWi

- El esquemático de referencia está en [`esquematico_wokwi.png`](esquematico_wokwi.png).
- Si simulas con el módulo **DS1307**, cambia `RTC_TYPE` a `0`.
- Si usas **DS3231**, deja `RTC_TYPE` en `1`.
- El RTC de WokWi puede arrancar con una hora por defecto; usa **Ajustar reloj** para ponerla en hora.

---

## Estado del proyecto

Compilado con `arduino-cli` para Arduino Nano:

- Flash: **29 268 / 30 720 bytes (95 %)**
- RAM: **1 435 / 2 048 bytes (70 %)**

El uso de flash es alto; si necesitas espacio, puedes cambiar `u8g2_font_helvB18_tf` por `u8g2_font_helvB14_tf`.

---

## Posibles mejoras

- Snooze (posponer la alarma 5 minutos).
- Detección de toma confirmada y registro histórico.
- Múltiples alarmas por medicamento.
- Configuración por puerto serial o Bluetooth.
- Carcasa impresa en 3D.

---

## Licencia

Este proyecto está bajo la licencia **MIT**. Consulta el archivo [LICENSE](LICENSE) para más detalles.
