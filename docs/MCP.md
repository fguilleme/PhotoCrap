# Piloter PhotoCrap avec MCP

[English](en/MCP.md)

PhotoCrap fournit un serveur MCP local pour permettre à Codex, Claude ou un
autre client compatible de consulter et retoucher les documents de l’application
ouverte. Le serveur `photocrap-mcp` est livré avec PhotoCrap, sans installation
de Python ou de Node.js.

## Connexion

1. Installez PhotoCrap à son emplacement définitif et ouvrez l’application.
2. Ouvrez **Réglages → Assistants (MCP)** et activez
   **Autoriser le pilotage local via MCP**.
3. Cliquez sur **Copier pour Codex**, puis exécutez la commande copiée dans
   un terminal. Sous Windows, utilisez PowerShell.
4. Pour Claude, cliquez sur **Copier pour Claude** et ajoutez l’entrée
   `photocrap` à votre configuration `mcpServers`.
5. Rechargez les serveurs MCP dans votre assistant. Gardez PhotoCrap ouvert
   et fermez ses dialogues avant de demander une retouche.

La configuration copiée contient le chemin de cette installation. Copiez-la
de nouveau si vous déplacez l’application. Sous Linux, la configuration d’une
AppImage utilise son chemin permanent et l’option `--mcp`.

Exemple pour une application macOS installée dans `/Applications` :

```sh
codex mcp add photocrap -- '/Applications/PhotoCrap.app/Contents/MacOS/photocrap-mcp'
```

Le bouton **Copier pour Claude** produit notamment :

```json
{
  "mcpServers": {
    "photocrap": {
      "command": "/Applications/PhotoCrap.app/Contents/MacOS/photocrap-mcp",
      "args": []
    }
  }
}
```

## Outils disponibles

| Outil | Usage |
| --- | --- |
| `list_documents` | Documents ouverts et identifiants stables |
| `get_document` | Dimensions, tous les calques, paramètres, historique et état des opérations |
| `get_preview` | Aperçu PNG de la composition, jusqu’à 1024 px |
| `get_adjustments` | Noms, valeurs par défaut et plages autorisées pour tous les réglages ou pour le `type` demandé |
| `create_document`, `open_document`, `activate_document` | Créer, ouvrir et choisir un document |
| `add_adjustment`, `set_adjustment` | Ajouter un réglage éditable et modifier ses paramètres |
| `set_layer` | Visibilité, opacité, nom ou verrouillage d’un calque |
| `history` | Annuler ou rétablir une étape |
| `retouch_portrait` | Créer les calques et masques de retouche automatique |
| `save_project`, `export_image` | Enregistrer un `.pcr` ou exporter une image |

Pour convertir une photo en noir et blanc, utilisez `add_adjustment` avec
`{"type":"blackWhite"}`. Ce calque règle séparément la luminosité des rouges,
jaunes, verts, cyans, bleus et magentas. Pour éclaircir les rouges et les
jaunes, passez à `set_adjustment` l’identifiant `activeLayerId` renvoyé par
l’ajout dans le champ `layer_id` et les valeurs `{"reds":49,"yellows":88}`
dans `parameters`. Les autres couleurs conservent leurs réglages. Pour une
version teintée, utilisez `tintEnabled` et `tintColor` au format `#RRGGBB`.

Les chemins de fichiers sont absolus. Les calques sont ciblés par leur `layerId`,
qui reste stable quand la pile change. Les calques des groupes repliés sont
accessibles sans déplier ces groupes à l’écran.

Après une ouverture, une retouche ou un enregistrement asynchrone, l’assistant
doit relire `get_document` jusqu’à `busy: false` et vérifier `lastError`. Il peut
ensuite consulter l’aperçu. Chaque modification de réglage forme une étape
d’annulation. Enregistrer et exporter nécessitent un chemin explicite ; remplacer
un fichier existant nécessite `overwrite: true`.

Le contrôle est désactivé par défaut. Une seule instance de PhotoCrap peut le
fournir dans votre session. L’indicateur **MCP actif** affiche la dernière
commande dans son infobulle. Désactivez l’option pour arrêter le serveur.

## Développement

Le client lance `photocrap-mcp` en **stdio**. Le serveur expose les outils MCP,
puis transmet leurs appels à l’application par un canal local limité à
l’utilisateur courant. Aucun port réseau n’est ouvert. La découverte des outils
fonctionne même si l’application est fermée ; les appels qui nécessitent un
document indiquent alors d’ouvrir PhotoCrap et d’activer MCP.

Le protocole négocie une version compatible jusqu’à `2025-11-25`. Les messages,
tailles d’aperçu, arguments et paramètres de réglage sont bornés et validés.
L’application refuse les modifications pendant un dialogue ou une opération
incompatible et respecte les calques verrouillés.

```sh
cmake --build build --target photocrap_mcp_tests PhotoCrap
ctest --test-dir build -R '^(mcp|mcp_ui)$' --output-on-failure
```

Pour ajouter l’essai d’interopérabilité avec le SDK Python officiel v2, installez
`mcp` dans un environnement de test, puis définissez
`PHOTOCRAP_MCP_SDK_PYTHON` avec le chemin de son interpréteur Python avant
d’exécuter `ctest`. Cette dépendance concerne uniquement cet essai facultatif.

[Spécification MCP](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle)
· [SDK Python officiel](https://github.com/modelcontextprotocol/python-sdk)
