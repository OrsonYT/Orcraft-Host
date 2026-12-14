<div align="center">
  <img src="sunshine.svg" alt="Orcraft Host" width="160" />
  <h1>Orcraft Host</h1>
  <p><strong>Serveur de streaming auto-hébergé basé sur <a href="https://github.com/LizardByte/Sunshine">Sunshine</a>, conçu pour l'écosystème <a href="https://github.com/OrsonYT/Orcraft-Streaming-Desktop">Orcraft Streaming</a> (basé sur <a href="https://moonlight-stream.org/">Moonlight</a>).</strong></p>
  <p>
    <a href="https://streaming.orcraft.net">
      <img src="https://img.shields.io/badge/Site%20Officiel-streaming.orcraft.net-6366f1?style=for-the-badge" alt="Site officiel Orcraft Streaming">
    </a>
    <a href="https://github.com/OrsonYT/Orcraft-Host/actions/workflows/build-windows.yml">
      <img src="https://img.shields.io/github/actions/workflow/status/OrsonYT/Orcraft-Host/build-windows.yml?branch=master&label=Windows%20Build&style=for-the-badge" alt="Build Windows">
    </a>
  </p>
</div>

---

## 📦 Écosystème Orcraft

| Projet | Plateforme | Dépôt GitHub | Basé sur |
| :--- | :--- | :--- | :--- |
| **Orcraft Host** *(ce dépôt)* | Serveur hôte (Windows) | [`OrsonYT/Orcraft-Host`](https://github.com/OrsonYT/Orcraft-Host) | [LizardByte / Sunshine](https://github.com/LizardByte/Sunshine) |
| **Orcraft Streaming Desktop** | Windows, macOS, Linux | [`OrsonYT/Orcraft-Streaming-Desktop`](https://github.com/OrsonYT/Orcraft-Streaming-Desktop) | [Moonlight PC (`moonlight-qt`)](https://github.com/moonlight-stream/moonlight-qt) |
| **Orcraft Streaming Android** | Android | [`OrsonYT/Orcraft-Streaming-Android`](https://github.com/OrsonYT/Orcraft-Streaming-Android) | [Moonlight Android](https://github.com/moonlight-stream/moonlight-android) |
| **Orcraft Streaming iOS** | iOS / iPadOS | [`OrsonYT/Orcraft-Streaming-iOS`](https://github.com/OrsonYT/Orcraft-Streaming-iOS) | [Moonlight iOS](https://github.com/moonlight-stream/moonlight-ios) |

---

## ✨ Nouveautés & Changements dans Orcraft Host

Par rapport à Sunshine officiel, **Orcraft Host** apporte :

### ⌨️ Clavier tactile Windows 11 automatique et instantané
- Ajout de l'endpoint sécurisé HTTPS `/orcraft/touchkeyboard?enabled=1|0` appelé automatiquement par **Orcraft Streaming Android & iOS** en mode **Tactile natif**.
- Modifie le réglage Windows 11 **« Afficher le clavier tactile → Toujours »** (`TouchKeyboardTapInvoke = 2` et `EnableDesktopModeAutoInvoke = 1` dans `HKEY_USERS\<SID>\Software\Microsoft\TabletTip\1.7` de l'utilisateur actif, y compris lorsque le service tourne en `SYSTEM` / Session 0).
- Publie la notification native Windows 11 **WNF** (`0x0f840539a3bcb035` via `RtlPublishWnfStateData`) dans la session interactive utilisateur (`--orcraft-wnf-touchkb`), pour une prise en compte **instantanée** sans redémarrer Windows ni ouvrir les Paramètres.
- **Restauration automatique** du réglage Windows d'origine dès que l'utilisateur quitte le mode tactile natif, désactive l'option dans le menu rapide, se déconnecte du stream ou ferme Orcraft Host.

### 👆 Support du vrai Tactile natif Windows
- Exploitation complète de l'injection tactile native Windows (`libvirtualhid`) avec **Orcraft Streaming Android & iOS** : **multitouch**, **zoom (pincement)**, **gestes tactiles** et **indicateurs visuels tactiles Windows**.

### 🖥️ Résolution & Mise à l'échelle Windows (DPI) automatiques par appareil (avec restauration)
- Ajout de l'endpoint HTTPS `/orcraft/display?width=<W>&height=<H>&scale=<S>` appelé de façon synchrone juste avant le lancement/reprise du stream depuis chaque client (**Desktop, Android, iOS**).
- Attend que `display_device::configure_display()` ait fini de désactiver l'écran physique et d'activer l'écran streamé avant d'appliquer les réglages sur l'écran actif principal (sans `CDS_UPDATEREGISTRY`, pour ne jamais réveiller l'écran physique ni casser la topologie).
- Applique la résolution demandée (si supportée par l'écran actif) et le niveau de **mise à l'échelle Windows** (`100%` à `300%`) via l'API DisplayConfig native, tout en sauvegardant l'état d'origine pour le **restaurer automatiquement** à la fermeture du stream.

### 🎙️ Microphone virtuel (`Orcraft Streaming Microphone`), 🔊 Haut-parleurs (`Haut-parleurs (Orcraft Streaming)`), 📷 Caméra virtuelle (`Orcraft Streaming Camera`) & 📋 Presse-papiers bidirectionnel
- **Microphone virtuel** (`/orcraft/mic`) : installe/configure automatiquement **VB-Cable** renommé proprement (**`Orcraft Streaming Microphone`** / `Microphone`), masque automatiquement les sorties internes inutiles (`CABLE In 16ch` et `CABLE Input` hors appel) et reçoit le flux PCM UDP basse latence depuis Orcraft Streaming Desktop.
- **Haut-parleurs virtuels** : renomme proprement le périphérique audio virtuel en **`Haut-parleurs (Orcraft Streaming)`**.
- **Caméra virtuelle** (`/orcraft/cam` & `/orcraft/cam/frame`) : inclut les filtres DirectShow natifs autonomes et signés **64-bit (`orcraft_vcam.dll`) et 32-bit (`orcraft_vcam32.dll`)** (**`Orcraft Streaming Camera`**) compatibles avec Discord, OBS, Zoom, Chrome et toutes les applications Windows, avec décodage JPEG matériel/natif via **Windows Imaging Component (WIC)** vers mémoire partagée.
- **Spécifications matérielles automatiques (`<OrcraftSpecs>`)** : transmet automatiquement le processeur et la carte graphique dédiée (en ignorant les GPU intégrés lorsqu'un GPU dédié est présent, ex. `Intel Core Ultra 9 / NVIDIA RTX 5070`) dans `/serverinfo` pour l'affichage sur les cartes PC de tous les clients Orcraft Streaming.
- **Bitrate vidéo en direct & adaptatif (`/orcraft/bitrate`)** : permet de modifier instantanément le bitrate en cours de stream sans redémarrer la session (`nvEncReconfigureEncoder` sur NVENC / mise à jour live FFmpeg), utilisé par le curseur de bitrate en direct et le mode **Bitrate adaptatif** sur Desktop, Android et iOS.
- **Copier-coller bidirectionnel** (`/orcraft/clipboard`) : lecture/écriture du presse-papiers Windows dans la session utilisateur interactive (`--orcraft-clipboard-get` / `--orcraft-clipboard-set`) pour tous les clients Desktop, Android et iOS.

### 🎨 Identité visuelle & Logo anneau Orcraft
- Nouveau logo officiel **anneau ambré/orange Orcraft** intégré sur l'interface web, les exécutables, l'installateur `.ico` et toutes les icônes système / tray Windows et macOS.

### 🎨 Interface Web, Tray Windows & Mises à jour Orcraft
- Branding **Orcraft Host** dans l'interface web (titre, barre de navigation, accueil FR/EN) et dans la zone de notification Windows (**« Open Orcraft Host »**).
- Vérification des mises à jour automatiques pointée vers les releases GitHub de [`OrsonYT/Orcraft-Host`](https://github.com/OrsonYT/Orcraft-Host).
- Section Ressources mise à jour avec les **4 dépôts GitHub Orcraft** et un encart de **remerciements à Sunshine (LizardByte) et Moonlight**.

### 🔐 Signature Windows & CI rapide
- Signature Authenticode officielle via **Azure Artifact Signing** (**Éditeur vérifié : Orcraft**) sur tous les exécutables (`sunshine.exe`, `sunshinesvc.exe`, etc.) et les installateurs `.msi`.
- Workflow GitHub Actions dédié (`build-windows.yml`) optimisé avec cache **`ccache`**, cache **MSYS2** et cache **npm** (builds rapides sur `Windows-AMD64`, `ARM64` inclus sur les tags de release).

---

## 🌐 Ce que l'écosystème Orcraft Streaming ajoute côté clients (Desktop, Android, iOS)

Pour profiter de toute l'expérience avec **Orcraft Host**, nos clients **Orcraft Streaming** ajoutent :
- **Vrai Tactile natif Windows + 3 modes tactiles** (Android & iOS) : *Trackpad*, *Souris directe* et *Tactile natif Windows* (multitouch, zoom, gestes, indicateurs visuels Windows + clavier tactile Windows 11 auto).
- **Menu Rapide (Quick Menu)** sur **Desktop, Android et iOS** : bouton circulaire flottant avec logo Moonlight (masquable sur PC, raccourci `⌘+⌥+O` sur macOS / `Win+Alt+O` sur Windows), plein écran, ancrage/désancrage libre de la souris, statistiques temps réel, réglage du bitrate, raccourcis Windows, manette virtuelle, redémarrage, déconnexion et extinction du PC.
- **Animations modernes** sur toutes les plateformes : capture figée et floutée du bureau lors du redémarrage du streaming + animation centrée de connexion au PC.

---

## ⬇️ Installation (Windows)

1. Ouvre l'onglet [**Actions → Build Windows (Orcraft)**](https://github.com/OrsonYT/Orcraft-Host/actions/workflows/build-windows.yml) sur ce dépôt.
2. Clique sur le dernier build vert et télécharge l'artifact **`build-Windows-AMD64`** en bas de la page.
3. Décompresse l'archive et lance l'installateur signé (`.msi` / `.exe`).
   > Tes paramètres, applications et appairages Sunshine existants sont automatiquement conservés.

Pour la documentation complète d'utilisation et de configuration matérielle (encodage NVIDIA, AMD, Intel, HDR, etc.), consulte la [documentation officielle de Sunshine](https://docs.lizardbyte.dev/projects/sunshine).

---

## 🙏 Remerciements & Crédits

**Orcraft Host** repose sur le travail remarquable de la communauté open-source. Un immense merci à :

- **L'équipe [LizardByte](https://github.com/LizardByte) et tous les [contributeurs de Sunshine](https://github.com/LizardByte/Sunshine/graphs/contributors)** pour ce serveur de streaming open-source performant, moderne et complet.
- **L'équipe [Moonlight Game Streaming](https://moonlight-stream.org/) et tous ses [contributeurs](https://github.com/moonlight-stream)** pour les clients open-source et le protocole de streaming faible latence.
- Tous les auteurs des bibliothèques open-source intégrées (FFmpeg, libvirtualhid, ViGEm, Boost, Qt, Vue.js, etc.).

## 📄 Licence

Ce projet conserve la licence **GPL-3.0** de Sunshine. Voir le fichier [LICENSE](LICENSE).
