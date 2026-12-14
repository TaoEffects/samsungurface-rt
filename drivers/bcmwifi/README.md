# bcmwifi — Broadcom BCM4354 (SM-T700) Miniport NDIS 6.30 (J4b Ethernet / J5a Native 802.11)

Pilote miniport NDIS 6.30 unique supportant deux modes sélectionnés par registre (`NativeWifi` dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters`) pour le module Broadcom **BCM4354** (`ACPI\EXYN5009`, Windows RT 8.1 ARM32) :

- **`NativeWifi = 0` (défaut, `bcmwifi.inf`)** : mode Ethernet émulé `NdisMedium802_3` + supplicant WPA2-PSK hôte (`bcmwifi_wpa2.c`) + `Ssid`/`Psk` dans le registre (**repli sûr J4b**).
- **`NativeWifi = 1` (`bcmwifi_wlan.inf`)** : mode **Native 802.11 ExtSTA** (`NdisMediumNative802_11`, `*IfType=71`, `UpperRange="ndis5"`, `LowerRange="wlan,ethernet"`) pour `nwifi.sys` / `wlansvc` / barre latérale Réseaux Windows 8.1 (jalon **J5a** : scan + liste BSS `netsh wlan show networks`).

## Compilation ARM32 (`WDM=1`, NDIS 6.30)

```sh
cd drivers
WDM=1 ./build-driver.sh bcmwifi \
  bcmwifi/bcmwifi.c bcmwifi/bcmwifi_dot11.c bcmwifi/bcmwifi_hw.c bcmwifi/bcmwifi_wpa2.c bcmwifi/dwmmc_sdio.c \
  -- "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/ndis.lib"
```

Produit `drivers/bcmwifi/build/bcmwifi.sys` (`Class=Net`, sans KMDF/WDF). Supprimer `drivers/bcmwifi/build/` avant tout commit.

## Blobs firmware et NVRAM

À copier dans `C:\Windows\System32\drivers\bcmwifi\` :
- `brcmfmac4354-sdio.bin` (4354 A1, ex. 7.35.349.28)
- `nvram_net.txt` (`klimt`)

## Identifiants Wi-Fi & MAC optionnelle (registre Windows, jamais en dur)

Poser `Ssid`, `Psk` (mode J4b uniquement, `NativeWifi=0`) et optionnellement `MacAddress` (`AA:BB:CC:DD:EE:FF`, `AA-BB-CC-DD-EE-FF` ou `AABBCCDDEEFF`) dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters` :

```cmd
reg add HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters /v Ssid /t REG_SZ /d "<SSID>" /f
reg add HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters /v Psk  /t REG_SZ /d "<PSK>"  /f
reg add HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters /v MacAddress /t REG_SZ /d "AA:BB:CC:DD:EE:FF" /f
```

### Bascule J5a (Wi-Fi natif) / repli J4b (Ethernet)

- **Activer J5a :** installer `bcmwifi_wlan.inf` (`pnputil -i -a bcmwifi_wlan.inf`, ou vérifier `NativeWifi=1` + réinstaller le pilote Net sur `bcmwifi_wlan.inf` pour re-binder `nwifi.sys`) ; puis tester `netsh wlan show interfaces` et `netsh wlan show networks mode=bssid`.
- **Repli J4b :** `reg add HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters /v NativeWifi /t REG_DWORD /d 0 /f` et réinstaller via `bcmwifi.inf`.

## Logs attendus (`usbdbg.py oslog`)

- `bcmwifi: DriverEntry (J4 NDIS 6.30)`
- `bcmwifi: J4 HW ready (WLC=2 ... MAC=...)`
- `bcmwifi: NDIS 6.30 MiniportInitializeEx OK`
- `bcmwifi: config Parameters chargee ssid="..." psk_len=...`
- `bcmwifi: WPA2 PMK ready (cached=0)`
- `bcmwifi: J4 assoc ssid="..." mode=WPA2-PSK(AES) (psk_len=...)`
- `bcmwifi: EAPOL RX len=...` / `bcmwifi: WPA2 EAPOL TX len=...` / `bcmwifi: key install idx=0 algo=4 len=16 ...`
- `bcmwifi: J4 PASS link up ssid="..." bssid=... rate=... Mbps`
- Puis `ipconfig` / `ping 8.8.8.8`.
