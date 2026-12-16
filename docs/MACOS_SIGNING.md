# Signature et notarisation des versions macOS

Les tags `v*` déclenchent la publication des DMG Apple Silicon et Intel.
Les deux utilisent le même certificat Developer ID Application et la même clé
d’équipe App Store Connect. Les branches et les demandes de fusion continuent
à produire des DMG de test signés ad hoc, sans identifiants Apple.

## Configuration du dépôt

1. Créer un [certificat Developer ID Application](https://developer.apple.com/help/account/certificates/create-developer-id-certificates)
   pour l’équipe qui publie PhotoCrap. Dans Trousseaux d’accès, exporter cette
   identité avec sa clé privée dans un fichier `.p12` protégé par mot de passe.
   Le fichier `.cer` seul ne contient pas la clé privée.
2. Dans [App Store Connect](https://appstoreconnect.apple.com/access/integrations/api),
   ouvrir **Utilisateurs et accès → Intégrations → API App Store Connect**.
   Créer une clé **d’équipe** dédiée à la notarisation, télécharger son fichier
   `.p8` et relever le Key ID et l’Issuer ID. Utiliser la même équipe que pour le certificat.
3. Définir les six [secrets Actions du dépôt](https://github.com/fguilleme/PhotoCrap/settings/secrets/actions)
   indiqués ci-dessous. Restreindre la création et la modification des tags `v*`
   aux responsables de publication et vérifier le code avant de le taguer.

| Secret | Valeur |
| --- | --- |
| `APPLE_CERTIFICATE_BASE64` | Fichier `.p12` encodé en Base64 |
| `APPLE_CERTIFICATE_PASSWORD` | Mot de passe choisi lors de l’export du `.p12` |
| `APPLE_TEAM_ID` | Identifiant de l’équipe figurant entre parenthèses dans le nom du certificat |
| `APPLE_API_KEY_BASE64` | Fichier privé `.p8` encodé en Base64 |
| `APPLE_API_KEY_ID` | Key ID de la clé App Store Connect |
| `APPLE_API_ISSUER_ID` | Issuer ID de l’équipe App Store Connect |

Pour renseigner les secrets depuis macOS avec GitHub CLI, adapter les chemins
des deux fichiers. Les quatre dernières commandes demandent la valeur sans
l’inscrire dans l’historique du terminal. Garder les fichiers privés hors du dépôt.

```sh
repo=fguilleme/PhotoCrap
base64 -i "$HOME/Keys/DeveloperID.p12" | gh secret set APPLE_CERTIFICATE_BASE64 --repo "$repo"
base64 -i "$HOME/Keys/AuthKey.p8" | gh secret set APPLE_API_KEY_BASE64 --repo "$repo"
gh secret set APPLE_CERTIFICATE_PASSWORD --repo "$repo"
gh secret set APPLE_TEAM_ID --repo "$repo"
gh secret set APPLE_API_KEY_ID --repo "$repo"
gh secret set APPLE_API_ISSUER_ID --repo "$repo"
```

## Contrôles de publication

Le [workflow](../.github/workflows/build.yml) vérifie la présence des secrets
avant de compiler. Leur validité est contrôlée pendant la signature et la
notarisation. Chaque runner macOS exécute le [script de publication](../packaging/macos/sign-release.sh)
après le déploiement de Qt et la suppression des architectures inutiles.

- Le script importe le certificat dans un trousseau temporaire et exige une seule
  identité Developer ID Application valide correspondant à l’équipe.
- Il signe les bibliothèques, les frameworks, le serveur MCP, les deux extensions
  Quick Look puis PhotoCrap avec horodatage sécurisé et Hardened Runtime.
- Il soumet l’application dans une archive ZIP temporaire à Apple, attend
  `Accepted`, puis agrafe et valide le ticket sur l’application. Il crée ensuite
  le DMG avec le raccourci Applications, le signe et répète la notarisation pour le DMG.
- Le workflow vérifie les signatures, les tickets et Gatekeeper sur le DMG et
  l’application montée en lecture seule. Il contrôle l’architecture et lance
  `photocrap-mcp --version`. Les sommes SHA-256 sont calculées après ces étapes.

Un échec sur une seule architecture bloque toute la release. Chaque soumission
dispose de 30 minutes. En cas de refus, consulter l’identifiant de soumission et le
journal Apple dans les logs du job. Après correction des identifiants, relancer les
jobs en échec sur le tag concerné. Les versions déjà publiées restent inchangées.

Voir les guides Apple sur la [signature de distribution](https://developer.apple.com/documentation/xcode/creating-distribution-signed-code-for-the-mac)
et la [notarisation automatisée](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow/).
