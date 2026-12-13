<div align="center">
  <img src="sunshine.svg" alt="Orcraft Host" width="160" />
  <h1>Orcraft Host</h1>
  <p><strong>Serveur de streaming auto-hébergé basé sur <a href="https://github.com/LizardByte/Sunshine">Sunshine</a>, conçu pour <a href="https://github.com/OrsonYT/moonlight-qt">Orcraft Streaming</a>.</strong></p>
  <p>
    <a href="https://github.com/OrsonYT/Sunshine/actions/workflows/build-windows.yml">
      <img src="https://img.shields.io/github/actions/workflow/status/OrsonYT/Sunshine/build-windows.yml?branch=master&label=Windows%20Build&style=for-the-badge" alt="Build Windows">
    </a>
  </p>
</div>

---

## 📦 Écosystème Orcraft

| Projet | Plateforme | Dépôt GitHub | Basé sur |
| :--- | :--- | :--- | :--- |
| **Orcraft Host** | Serveur hôte (Windows) | [`OrsonYT/Sunshine`](https://github.com/OrsonYT/Sunshine) | [LizardByte / Sunshine](https://github.com/LizardByte/Sunshine) |
| **Orcraft Streaming Desktop** | Windows, macOS, Linux | [`OrsonYT/moonlight-qt`](https://github.com/OrsonYT/moonlight-qt) | [Moonlight PC (`moonlight-qt`)](https://github.com/moonlight-stream/moonlight-qt) |
| **Orcraft Streaming Android** | Android | [`OrsonYT/moonlight-android`](https://github.com/OrsonYT/moonlight-android) | [Moonlight Android](https://github.com/moonlight-stream/moonlight-android) |
| **Orcraft Streaming iOS** | iOS / iPadOS | [`OrsonYT/moonlight-ios`](https://github.com/OrsonYT/moonlight-ios) | [Moonlight iOS](https://github.com/moonlight-stream/moonlight-ios) |

---

## ✨ Nouveautés & Changements dans Orcraft Host

Par rapport à Sunshine officiel, **Orcraft Host** apporte les ajouts suivants :

### ⌨️ Clavier tactile Windows 11 automatique et instantané
- Ajout de l'endpoint sécurisé HTTPS `/orcraft/touchkeyboard?enabled=1|0` utilisé par **Orcraft Streaming Android & iOS** en mode **Tactile natif**.
- Active automatiquement le réglage Windows 11 **« Afficher le clavier tactile → Toujours »** (`TouchKeyboardTapInvoke = 2` et `EnableDesktopModeAutoInvoke = 1` dans la ruche `HKEY_USERS\<SID>\Software\Microsoft\TabletTip\1.7` de l'utilisateur actif, même lorsque le service tourne en `SYSTEM` / Session 0).
- Publie la notification native Windows 11 **WNF** (`0x0f840539a3bcb035` via `RtlPublishWnfStateData`) dans la session interactive utilisateur (`--orcraft-wnf-touchkb`), ce qui rend l'activation et la désactivation **instantanées** sans redémarrer Windows ni ouvrir les Paramètres.
- **Restauration automatique** du réglage Windows d'origine dès que l'utilisateur quitte le mode tactile natif, désactive l'option dans le menu rapide, se déconnecte du stream ou ferme Orcraft Host.

### 🎨 Interface Web & Système Windows (Orcraft Host)
- Branding **Orcraft Host** dans l'interface web (titre, barre de navigation, accueil FR/EN) et dans l'icône de la barre des tâches Windows (**« Open Orcraft Host »**).
- Vérification des mises à jour redirigée vers les releases GitHub de [`OrsonYT/Sunshine`](https://github.com/OrsonYT/Sunshine).
- Carte Ressources mise à jour avec les 4 dépôts Orcraft et une section de remerciements dédiée à Sunshine & Moonlight.

### 🔐 Signature Windows & CI optimisée
- Signature authenticode officielle via **Azure Artifact Signing** (**Éditeur vérifié : Orcraft**) sur les exécutables (`sunshine.exe`, `sunshinesvc.exe`, etc.) et les installateurs `.msi`.
- Workflow GitHub Actions dédié (`build-windows.yml`) avec cache **`ccache`**, cache **MSYS2** et cache **npm** pour des builds Windows rapides.

---

## ⬇️ Installation (Windows)

1. Ouvre l'onglet [**Actions → Build Windows (Orcraft)**](https://github.com/OrsonYT/Sunshine/actions/workflows/build-windows.yml) sur ce dépôt.
2. Clique sur le dernier build vert puis télécharge l'artifact **`build-Windows-AMD64`** en bas de la page.
3. Décompresse l'archive et lance l'installateur signé (`.msi` / `.exe`).
   > Tes paramètres, applications et appairages Sunshine existants sont automatiquement conservés.

Pour toute la documentation complète d'utilisation et de configuration matérielle (encodage NVIDIA, AMD, Intel, HDR, etc.), consulte la [documentation officielle de Sunshine](https://docs.lizardbyte.dev/projects/sunshine).

---

## 🙏 Remerciements & Crédits

**Orcraft Host** repose entièrement sur le travail extraordinaire de la communauté open-source. Un immense merci à :

- **L'équipe [LizardByte](https://github.com/LizardByte) et tous les [contributeurs de Sunshine](https://github.com/LizardByte/Sunshine/graphs/contributors)** pour ce serveur de streaming open-source performant, moderne et complet.
- **L'équipe [Moonlight Game Streaming](https://moonlight-stream.org/) et tous ses [contributeurs](https://github.com/moonlight-stream)** pour les clients open-source et le protocole de streaming faible latence.
- Tous les auteurs des bibliothèques open-source intégrées (FFmpeg, libvirtualhid, ViGEm, Boost, Qt, Vue.js, etc.).

## 📄 Licence

Ce projet conserve la licence **GPL-3.0** de Sunshine. Voir le fichier [LICENSE](LICENSE) pour plus de détails.
