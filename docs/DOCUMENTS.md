# Documents multiples

Chaque document possède son onglet au-dessus du canevas, ses calques, ses masques,
sélections, tracés, historique et rendus en arrière-plan. Le zoom, le défilement
et la rotation de la vue sont conservés lors des changements d’onglet.

La barre des documents regroupe Ouvrir, Nouveau, Annuler, Rétablir et Exporter.
Le zoom, la taille réelle et l’adaptation à la fenêtre se trouvent sous le canevas.
Dans **Affichage → Espace de travail → Retouche portrait**, le Navigateur et les Calques
restent visibles. Les onglets voisins donnent accès à l’Histogramme et à l’Historique.
Au-dessus du Navigateur, choisissez un correcteur, le tampon, Densité − ou Densité +,
ou lancez une séparation de fréquences. Choisissez **Retouche générale** pour retrouver votre disposition habituelle.
Chaque espace mémorise ses panneaux. **Affichage → Panneaux → Rétablir la disposition de retouche**
rétablit la disposition initiale de l’espace actif.

**Retoucher un portrait**, dans cet espace ou dans le menu **+** des calques,
analyse les visages de l’image visible sur votre ordinateur. Une sélection limite les corrections
à cette zone. Selon le résultat, la commande crée jusqu’à sept calques de pixels transparents
au sommet de la pile pour les imperfections, les rougeurs, les cernes et les brillances. Deux calques permettent d’atténuer séparément les marques sombres du front et des joues, puis celles du menton et de la mâchoire. **Finition du teint** réchauffe et éclaircit les tons moyens de la peau et adoucit légèrement les pores. Son curseur permet de doser cet effet séparément. L’opacité du calque de brillances permet de doser les reflets sur la peau. Chaque calque possède un masque de fusion éditable qui montre les zones détectées. Peignez en noir sur le masque pour protéger un détail, ou en blanc pour rétablir la correction. La détection tient compte des contours continus de la photo pour éviter de les effacer ou d’y prélever de la texture. Pour une tache localisée, PhotoCrap reconstruit le teint à partir de la peau voisine. Il conserve les pores de la zone lorsque leur contraste est comparable et emprunte de la texture si le défaut les altère. Rouvrez **Retoucher un portrait** pour régler les calques existants. Chaque curseur permet de prévisualiser une correction. L’atténuation des rougeurs peut atteindre 200 % en mode de fusion Couleur. Cliquez sur l’œil d’une correction pour comparer, ou sur **Créer de nouveaux calques** pour analyser de nouveau l’image visible.

## Ouvrir et créer

**Fichier → Ouvrir**, les fichiers récents et les fichiers transmis par le système
ouvrent un document distinct. Déposer une ou plusieurs images dans la zone
principale ou l’accueil ouvre un onglet par fichier. Un fichier déjà ouvert est
activé au lieu d’être chargé une deuxième fois. Le document vierge initial peut
être réutilisé pour la première ouverture ; les autres documents sont conservés.
**Nouveau…** crée un onglet indépendant. Les images RAW conservent leur développement
asynchrone et la précision 16 bits.

Le dépôt dans la pile des calques et **+ → Importer… → Image comme calque…** continuent à
importer dans le document actif, sans créer d’onglet.

## Naviguer, enregistrer et fermer

Avec deux documents ouverts, choisissez **Affichage → Documents côte à côte**
ou cliquez sur l’icône à deux volets dans la barre des documents. Cliquez dans
un volet pour y retoucher la photo. Les outils, les calques et l’historique
suivent le document actif. Si d’autres onglets sont ouverts, cliquez sur l’un
d’eux pour remplacer le document du volet actif. Un second clic sur l’icône
rétablit la vue à un seul document.

Pour comparer un détail, activez **Lier le zoom et le déplacement** avec l’icône de chaîne à côté des deux volets. Les deux photos utilisent le même pourcentage de zoom et restent centrées sur la même position relative. Vous pouvez aussi faire glisser la photo de comparaison ou y utiliser la molette. Cliquez de nouveau sur la chaîne pour reprendre la navigation indépendante.

Cliquer un onglet affiche son document et rétablit sa vue. Le point indique des
modifications non enregistrées ; une activité ou un résultat IA en attente est
également signalé dans l’onglet. **Enregistrer** et **Exporter** concernent uniquement
le document actif. Les raccourcis **Fermer le document**, **Document suivant** et
**Document précédent** sont modifiables dans **Réglages → Raccourcis clavier**.

La croix de l’onglet ou **Fichier → Fermer le document** demande quoi faire des
modifications. Une demande IA ou un résultat en attente demande aussi confirmation ;
fermer ce document annule sa demande. Fermer le dernier onglet laisse un document
vierge disponible.

**Quitter** vérifie tous les documents, y compris ceux qui ne sont pas affichés.
Enregistrer, abandonner ou annuler est proposé pour chaque document concerné.
Annuler laisse tous les onglets ouverts ; aucun n’est détruit pendant cette revue.
Les ouvertures transmises par le système pendant une saisie modale ou une sauvegarde
sont mises en attente, puis traitées lorsque l’interface redevient disponible.

## Résultat IA dans un nouveau document

Dans **Créer avec l’IA… → Destination**, choisir :

- **Nouveau calque dans ce document** : le résultat retrouve son placement et les
  dimensions du document source, comme auparavant.
- **Nouveau document · résolution native** : le résultat conserve les dimensions
  renvoyées par le fournisseur, sans remise à l’échelle vers l’ancien canevas.
  Un document non enregistré est créé avec un calque, les informations IA et
  le masque éventuel remis à l’échelle. Les pixels et l’historique de la source
  restent intacts.

Topaz et Real-ESRGAN proposent le nouveau document par défaut. Les autres profils
proposent le nouveau calque, tout en permettant de choisir le nouveau document.
La source IA originale et ses petites dimensions restent disponibles pour éviter
d’envoyer une version déjà agrandie avant l’upscale.

La demande reste attachée à son document d’origine lorsqu’on change d’onglet.
Si elle termine alors qu’un autre onglet est actif, le résultat est ajouté sans
voler le focus. Une édition ou un dialogue en cours empêche également ce changement
automatique de document. Fermer le document source annule le traitement associé.

Les limites IA restent **32 Mpx et 16 384 px par côté**. Le document résultant
utilise la profondeur de travail 8 ou 16 bits de sa source ; une réponse 8 bits
convertie en document 16 bits n’acquiert pas de précision supplémentaire.
Le format des projets `.pcr` reste inchangé et chaque fichier contient un document.
