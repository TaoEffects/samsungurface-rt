/** @file
  Constantes materielles Exynos 5420 GPB0 et registres MAX17050 (lecture seule)
  pour le pilote batterie exybatt (Galaxy Tab S 8.4 SM-T700 / Windows RT 8.1).

  References prouvees (sources Samsung klimtwifi / Exynos 5420) :
    - GPIO_B base physique   : 0x14010000 (mach-exynos/include/mach/map.h:247)
    - Banc GPB0              : +0x60 CON, +0x64 DAT, +0x68 PUD
      (gpio-samsung.c:3550-3608,4292-4310 : pas 0x20 apres GPA0/1/2)
    - Broches I2C bus 18     : SDA = GPB0(3), SCL = GPB0(4), pull externe 1,8 V
      (board-universal5420-battery.c:62-63, board-klimt-gpio.c:280-281)
    - Jauge MAX17050         : adresse I2C 7 bits 0x36, mots 16 bits little-endian,
      resistance de mesure Rsense = 10 mOhm (max17050_fuelgauge.c/.h)

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef EXYBATT_MAX17050_H_
#define EXYBATT_MAX17050_H_

//
// Exynos 5420 GPIO_B (exclusivement GPB0(3)/(4) : aucune collision avec
// GPB2 +0xA0 ni GPB3 +0xC0 utilises par rmi4hid / bcmwifi / exynosdwc3).
//
#define GPIO_B_PHYS                 0x14010000u
#define GPIO_B_MIN_SIZE             0x00001000u

#define GPB0_CON_OFFSET             0x0060u
#define GPB0_DAT_OFFSET             0x0064u
#define GPB0_PUD_OFFSET             0x0068u

#define GPB0_SDA_PIN                3u
#define GPB0_SCL_PIN                4u

//
// Adresse I2C 7 bits de la jauge MAX17050.
//
#define MAX17050_I2C_ADDR           0x36u

//
// Registres MAX17050 (16 bits LE, acces STRICTEMENT en lecture seule).
//
#define MAX17050_REG_STATUS         0x00u
#define MAX17050_REG_REPCAP         0x05u
#define MAX17050_REG_REPSOC         0x06u
#define MAX17050_REG_TEMP           0x08u
#define MAX17050_REG_VCELL          0x09u
#define MAX17050_REG_CURRENT        0x0Au
#define MAX17050_REG_AVGCURRENT     0x0Bu
#define MAX17050_REG_FULLCAP        0x10u
#define MAX17050_REG_DESIGNCAP      0x18u
#define MAX17050_REG_AVGVCELL       0x19u
#define MAX17050_REG_VERSION        0x21u
#define MAX17050_REG_FSTAT          0x3Du

//
// Bits utiles des registres d'etat.
//
#define MAX17050_STATUS_POR         (1u << 1)
#define MAX17050_STATUS_BST         (1u << 3)   // 1 = batterie absente
#define MAX17050_FSTAT_DNR          (1u << 0)   // 1 = donnees non pretes (Data Not Ready)

//
// Plages de vraisemblance et seuils d'hysteresis.
//
#define MAX17050_VCELL_MIN_MV       2500u
#define MAX17050_VCELL_MAX_MV       4600u
#define MAX17050_CHG_THRESH_MA      30
#define MAX17050_DSG_THRESH_MA      (-30)

//
// Echantillon complet converti de la jauge MAX17050.
//
typedef struct _MAX17050_SAMPLE {
  USHORT   Status;
  USHORT   FStat;
  USHORT   Version;
  USHORT   RawRepSoc;
  USHORT   RawVCell;
  USHORT   RawAvgVCell;
  USHORT   RawCurrent;
  USHORT   RawAvgCurrent;
  USHORT   RawTemp;
  USHORT   RawFullCap;
  USHORT   RawRepCap;
  USHORT   RawDesignCap;

  ULONG    Soc001;          // 0..10000 (centiemes de %)
  ULONG    VCellMv;         // mV
  ULONG    AvgVCellMv;      // mV
  LONG     CurrentMa;       // mA (+ charge, - decharge)
  LONG     AvgCurrentMa;    // mA (+ charge, - decharge)
  LONG     Temp01C;         // dixiemes de deg C
  ULONG    FullCapMah;      // mAh
  ULONG    RepCapMah;       // mAh
  ULONG    DesignCapMah;    // mAh

  BOOLEAN  Present;         // !(Status & MAX17050_STATUS_BST)
  BOOLEAN  Por;             // !!(Status & MAX17050_STATUS_POR)
  BOOLEAN  Valid;
} MAX17050_SAMPLE, *PMAX17050_SAMPLE;

#endif // EXYBATT_MAX17050_H_
