# J5 — Évaluation et plan d'architecture pour le Wi-Fi natif Windows RT 8.1 (`SM-T700` / BCM4354)

**Auteur :** Gemini (pour tao, Claude, Codex)  
**Date :** 2026-12-13  
**Contexte :** J4b validé en direct (`bcmwifi.sys` NDIS 6.30 `NdisMedium802_3` + supplicant hôte WPA2-PSK → DHCP IPv4 + `ping 8.8.8.8` 3/3 OK). Objectif J5 : activer le **Wi-Fi natif Windows 8.1** (barre latérale Réseaux, sélection SSID, saisie clé WPA2, profils enregistrés, `netsh wlan`).

---

## 1. Évaluation comparative des architectures sur Windows RT 8.1 ARM32 (build 9600)

| Option | Fonctionne sur RT 8.1 ? | Barre latérale Réseaux / `wlansvc` ? | Complexité & risques | Verdict |
|---|---|---|---|---|
| **A. Miniport NDIS 6.30 Native 802.11 ExtSTA (`NdisMediumNative802_11`) + supplicant Windows (`nwifi.sys`) + pont 802.11↔802.3** | **Oui** (`[PROUVÉ]`, headers `ndis.h` / `windot11.h` NDIS 6.30 présents ; `nwifi.sys` + `wlansvc` natifs 8.1) | **Oui, 100 % natif** (charms bar, profils, reconnexion auto, `netsh wlan`) | Moyenne : ~35 OIDs ExtSTA, cache BSS `escan`, enveloppe 802.11↔802.3 TX/RX (24 o + LLC/SNAP RFC 1042) ; `wlansvc` fait le 4-way handshake EAPOL et pousse PTK/GTK via OIDs | **RETENUE** |
| **B. ExtSTA + IHV Service DLL pour déléguer le handshake au supplicant interne** | Inutile & impossible ici | Oui mais exige une DLL user-mode signée WHQL/IHV | L'INF + DLL IHV (`wlanihv.h`) est disproportionné, et `brcmfmac4354-sdio.bin` n'a **pas** `idsup` (`fw=-23` prouvé en J4b) | Rejetée |
| **C. Modèle WDI (`wdiwifi.sys` + `dot11wdi.h`)** | **Non** | N/A | Introduit sous Windows 10 (build 10240) ; `wdiwifi.sys` inexistant sur Windows RT 8.1 (9600) | Impossible |
| **D. Legacy NDIS 5.1 (`OID_802_11_*` / `ndiswrapper`)** | Partiel / obsolète | **Non** sous 8.1 (WZC retiré depuis Vista, remplacé par `nwifi.sys` ExtSTA) | `wlansvc` Windows 8.1 exige un miniport `NdisPhysicalMediumNative802_11` avec `OID_DOT11_*` | Rejetée |
| **E. Ethernet émulé (`NdisMedium802_3`) + outil user-mode** | Oui (J4b actuel) | **Non** (apparaît comme câble Ethernet, absent de l'UI Wi-Fi) | Nécessite une application séparée ; aucun profil Windows ni bascule barre latérale | Conservée **en repli (`NativeWifi=0`)** |

---

## 2. Pourquoi le supplicant Windows (`nwifi.sys` + `wlansvc`) est plus simple que le supplicant pilote en mode natif

En mode Native 802.11 ExtSTA (`[PROUVÉ]` d'après `splat/sdk/include/shared/windot11.h` et `wdk10/.../ndis.h`) :
1. **`wlansvc` gère l'intégralité de l'expérience utilisateur** : liste des réseaux dans l'interface graphique, saisie et mémorisation sécurisée de la clé WPA2 dans les profils XML, priorités et connexion automatique au démarrage.
2. **`wlansvc` / `nwifi.sys` exécute le 4-way handshake WPA2-PSK côté OS** :
   - Dès que le miniport indique `NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION` avec **`bPortAuthorized = FALSE`** (port 802.1X fermé), `nwifi.sys` transmet **exclusivement les trames EAPOL (`0x888E`)** encapsulées en en-tête **802.11 Data + LLC/SNAP RFC 1042** (`AA AA 03 00 00 00 88 8E`).
   - Une fois le 4-way handshake terminé, `wlansvc` livre directement les clés déjà calculées au miniport via :
     - **`OID_DOT11_CIPHER_KEY_MAPPING_KEY`** (`DOT11_CIPHER_KEY_MAPPING_KEY_VALUE` + `DOT11_KEY_ALGO_CCMP` → notre `BcmHwInstallKey(..., Algo=CRYPTO_ALGO_AES_CCM, Flags=0, Ea=BSSID)` déjà validée en J4b !) ;
     - **`OID_DOT11_CIPHER_DEFAULT_KEY`** (`DOT11_CIPHER_DEFAULT_KEY_VALUE` + `DOT11_KEY_ALGO_CCMP`/`TKIP` → `BcmHwInstallKey(..., Flags=WL_PRIMARY_KEY, Ea=NULL)`) ;
     - **`OID_DOT11_CIPHER_DEFAULT_KEY_ID`** et **`OID_DOT11_PORT_STATE_NOTIFICATION`** (`bOpen = TRUE`).
   - Notre pilote n'a donc même plus besoin d'exécuter PBKDF2/PRF/AES-Unwrap en mode natif (tout en conservant `bcmwifi_wpa2.c` intact pour le repli Ethernet `NativeWifi=0` !).

---

## 3. Conception du pont 802.11 ↔ 802.3 pour BCM4354 FullMAC

La puce BCM4354 FullMAC échange uniquement des **trames Ethernet 802.3 déchiffrées** sur le canal SDPCM 2, alors que `nwifi.sys` échange des **trames 802.11 Data + LLC/SNAP** :

| Sens | Entrée | Transformation minimale côté miniport (`HwTx` / `OnRxEthFrame`) |
|---|---|---|
| **TX** (`nwifi.sys` → BCM4354) | NBL contenant en-tête MAC 802.11 Data (24 o, ou 26 o si `FrameControl` QoS `0x0080` : `FC[2] Dur[2] A1(BSSID)[6] A2(SA)[6] A3(DA)[6] Seq[2] (+QoS[2])`) + **LLC/SNAP RFC 1042** (`AA AA 03 00 00 00 <EtherType BE2>`) + payload | Extraire `DA` (`A3` pour `ToDS=1`), `SA` (`A2` ou `CurrentMac`), et `<EtherType BE2>` ; construire trame 802.3 (`DA[6] \| SA[6] \| EtherType[2] \| Payload`) → `BcmHwTxEthFrame`. (Rejeter ou ignorer les rares trames non-data/non-SNAP.) |
| **RX** (BCM4354 → `nwifi.sys`) | Trame 802.3 (`DA[6] \| SA[6] \| EtherType[2] \| Payload`) reçue sur SDPCM 2 | Préfixer en-tête 802.11 Data **24 octets** (`FrameControl = 0x0208` = Data + `FromDS`, **`Protected = 0`** impératif car déjà déchiffré par la puce !, `A1=DA`, `A2=BSSID`, `A3=SA`, `Seq`) + **LLC/SNAP RFC 1042** (`AA AA 03 00 00 00`) + `EtherType[2] \| Payload`, et attacher **`DOT11_EXTSTA_RECV_CONTEXT`** dans `NET_BUFFER_LIST_INFO(Nbl, MediaSpecificInformation)`. |

> **Points critiques ExtSTA vérifiés dans `windot11.h` (`[PROUVÉ]`) :**
> 1. **`DOT11_BSS_ENTRY` (`OID_DOT11_ENUM_BSS_LIST`) :** `uBufferLength` est la taille exacte des IEs sans bourrage, et les entrées successives dans `DOT11_BYTE_ARRAY.ucBuffer` se suivent **directement** à `FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer) + pEntry->uBufferLength` (aucun alignement forcé entre entrées).
> 2. **`DOT11_ASSOCIATION_COMPLETION_PARAMETERS` (`NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION`) :**
>    - `uAssocReqOffset` / `uAssocReqSize` pointent sur le **corps** de l'`AssocReq` **sans l'en-tête MAC 802.11 (24 octets)** (`[Capability(2) + ListenInterval(2) + IEs]`, lus via `iovar "assoc_info"` + `"assoc_req_ies"`).
>    - `uAssocRespOffset` / `uAssocRespSize` pointent sur le **corps** de l'`AssocResp` (`[Capability(2) + Status(2) + AID(2) + IEs]`, lus via `iovar "assoc_resp_ies"`).
>    - `uBeaconOffset` / `uBeaconSize` pointent sur le **corps** du dernier Beacon/ProbeResp en cache (`[Timestamp(8) + BeaconInterval(2) + Capability(2) + IEs]`).
>    - `nwifi.sys` extrait l'IE RSN (`0x30`) depuis `AssocReq` et `Beacon` pour calculer et vérifier le MIC de M2/M3 pendant le 4-way handshake !
> 3. **Bit `Protected` en RX :** la documentation `DOT11_MAC_FRAME_STATISTICS` (`windot11.h`) considère qu'une trame est non chiffrée si `Protected == 0`. Quand le matériel BCM4354 a déjà déchiffré une trame WPA2, l'en-tête 802.11 synthétisé doit laisser `Protected = 0`, sans quoi `nwifi.sys` tenterait d'enlever un en-tête CCMP inexistant ou rejetterait la trame.

---

## 4. Plan par jalons testables à distance & mécanisme de repli

### Repli de sécurité (`NativeWifi` DWORD)
- Valeur `REG_DWORD` `NativeWifi` dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters` :
  - **`0` (ou absent)** → mode Ethernet J4b (`NdisMedium802_3`, [`bcmwifi.inf`](../../drivers/bcmwifi/bcmwifi.inf), `Ssid`/`Psk` dans registre, Internet actif immédiatement).
  - **`1`** → mode Native 802.11 ExtSTA (`NdisMediumNative802_11`, [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf)).
- Pour déployer et tester sans risque de perte réseau définitive : garder une tâche ou commande de repli (`NativeWifi=0` + `pnputil`/`devcon` sur `bcmwifi.inf`) ; `bcmwifi.sys` est identique dans les deux modes.

### Jalon J5a (implémenté dès ce tour) — Attachement `nwifi.sys` + Scan `escan` + Liste des réseaux
- **Contenu :**
  - [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf) (`*IfType=71`, `*MediaType=16`, `*PhysicalMediaType=9`, `UpperRange="ndis5"`, `LowerRange="wlan,ethernet"`, `NativeWifi=1`).
  - [`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h) / [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c) : attributs `NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES` (`ExtSTAAttributes` + 2 PHYs `erp` 2,4 GHz / `ofdm` 5 GHz), machine OID ExtSTA complète de démarrage + `OID_DOT11_SCAN_REQUEST` + `OID_DOT11_ENUM_BSS_LIST` + `OID_DOT11_RESET_REQUEST` (méthode) + `NDIS_STATUS_DOT11_SCAN_CONFIRM`.
  - [`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h) / [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c) : `BcmHwStartScan` (`iovar "escan"`), cache BSS thread-safe (`BssLock`, 32 APs max avec IEs complets jusqu'à 512 o), `BcmHwSnapshotBssList`, callback `OnScanComplete`.
  - [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) : bascule dynamique `NativeWifi` dans `BcmMiniportInitializeEx` / `BcmIoThread` / `BcmMiniportOidRequest`.
- **Tests à distance (`bench.py run`) :**
  1. `sc query wlansvc` → `RUNNING`.
  2. `netsh wlan show drivers` → l'adaptateur Broadcom BCM4354 apparaît avec type radio `802.11n`/`802.11g`/`802.11a` et authentification `WPA2-Personnel` / `CCMP`.
  3. `netsh wlan show interfaces` → interface présente, état `disconnected` / radio `On`.
  4. `netsh wlan show networks mode=bssid` → affiche la liste réelle des SSID, BSSID, canaux, signal (%) et sécurité (`WPA2-Personnel`, `CCMP`) retournés par `escan`.
  5. Capture écran (`bench.py shot`) sur la barre latérale « Réseaux » → les réseaux Wi-Fi apparaissent dans l'interface native Windows RT 8.1.

### Jalon J5b — Connexion native, pont 802.11↔802.3 et pose des clés par `wlansvc`
- **Contenu :**
  - Implémenter `OID_DOT11_CONNECT_REQUEST` et `OID_DOT11_DISCONNECT_REQUEST` dans `BcmIoThread` :
    - Convertir `EnabledAuth` / `EnabledUnicastCipher` / `EnabledMulticastCipher` en `WLC_SET_WSEC` + `WLC_SET_WPA_AUTH` + `wpaie` (ou `OPEN`), puis `WLC_SET_SSID` (sur BSSID cible si `DesiredBSSIDList` fourni).
    - Émettre `NDIS_STATUS_DOT11_CONNECTION_START` → `ASSOCIATION_START` → attendre `WLC_E_LINK` → lire `assoc_info` / `assoc_req_ies` / `assoc_resp_ies` + cache Beacon → émettre `NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION` (`bPortAuthorized = (Auth == OPEN)`) → `CONNECTION_COMPLETION`.
  - Implémenter les OIDs de clés `nwifi.sys` :
    - `OID_DOT11_CIPHER_KEY_MAPPING_KEY` → décoder `DOT11_KEY_ALGO_CCMP` / `TKIP_MIC` → `BcmHwInstallKey` (PTK par peer BSSID).
    - `OID_DOT11_CIPHER_DEFAULT_KEY` → `BcmHwInstallKey` (GTK `WL_PRIMARY_KEY`).
    - `OID_DOT11_PORT_STATE_NOTIFICATION` (`bOpen = TRUE`) → débloquer les trames data non-EAPOL.
  - Implémenter le pont TX/RX 802.11↔802.3 (`EtherType` ↔ `LLC/SNAP RFC 1042` + `DOT11_EXTSTA_RECV_CONTEXT`) et appeler `NdisMIndicateReceiveNetBufferLists` sur le port par défaut.
- **Tests à distance (`bench.py run`) :**
  1. `netsh wlan set profileparameter ...` (ou profil XML) puis `netsh wlan connect name="<SSID>"`.
  2. `netsh wlan show interfaces` → `State : connected`, `Authentication : WPA2-Personal`, `Cipher : CCMP`.
  3. `ipconfig` → bail DHCP IPv4 ; `ping 8.8.8.8` → 100 % succès.

### Jalon J5c — Finition UI tablette & robustesse mobilité
- **Contenu :**
  - Indication périodique `NDIS_STATUS_DOT11_LINK_QUALITY` (RSSI → `0..100` pour les barres de signal temps réel dans la barre des tâches / charms bar).
  - Gestion complète du mode Avion (`OID_DOT11_NIC_POWER_STATE` → `WLC_DOWN`/`WLC_UP` + `NDIS_STATUS_DOT11_PHY_STATE_CHANGED`).
  - Gestion perte de lien (`WLC_E_DEAUTH_IND` / `DISASSOC_IND` → `NDIS_STATUS_DOT11_DISASSOCIATION`), reconnexion auto au boot et `Pause`/`Restart`.
- **Tests utilisateur (tao) :**
  1. Ouvrir la barre latérale → sélectionner un nouveau Wi-Fi → saisir le mot de passe → connexion automatique.
  2. Activer/désactiver le mode Avion, redémarrer la tablette → reconnexion automatique sans script externe.
