## Nouveautés de Rust Desktop Icons 1.6.0

### Nouveautés

- **Option pour ouvrir d'un simple clic (#8) :** les icônes s'ouvrent d'un clic, d'un double clic ou comme dans l'Explorateur, au choix.
- **Option pour verrouiller les icônes d'une zone (#9) :** ses icônes ne peuvent plus être déplacées, supprimées ou renommées par erreur ; les nouveaux fichiers y arrivent toujours.
- **Nouveau menu contextuel court (#10) :** un clic droit sur une icône ouvre un menu court et instantané où épingler vos commandes Windows ; Maj+clic droit ouvre le menu complet.
- **Personnaliser une seule zone depuis son clic droit :** Personnaliser… règle son apparence et son comportement sans toucher aux autres.
- **Changer l'icône d'un élément depuis son clic droit :** Changer d'icône… donne l'icône de votre choix à un fichier, un dossier ou un raccourci ; Restaurer l'icône la lui rend.
- **Insérer des espaces vides et des séparateurs depuis le clic droit :** Insérer ▸ Espace vide ou Séparateur aère une zone, et ils se déplacent comme des icônes.
- **Déplacer les onglets depuis le clic droit d'une zone :** Déplacer l'onglet à gauche ou à droite (en haut ou en bas sur une barre latérale).
- **Réglage de l'arrondi de chaque coin :** chaque coin des zones a son propre rayon, de carré à 16 px.
- **Option de recherche dès la frappe :** dans Comportement ▸ Ouverture, taper une lettre filtre la zone.
- **Barre affichée hors d'une zone sans titre :** la barre apparaît au-dessus de la zone s'il y a la place, sans couvrir les icônes.
- **Renommage d'un clic lent :** un second clic sur le nom d'une icône sélectionnée la renomme, comme dans l'Explorateur.
- **Détection d'un Bureau synchronisé par OneDrive :** l'appli propose une fois de garder les fichiers sur le Bureau.

### Améliorations

- **Nouveau réglage par défaut, fichiers gardés sur le Bureau :** sur une nouvelle installation, une zone masque seulement leurs icônes, donc l'Explorateur, OneDrive et vos scripts les trouvent toujours ; votre réglage actuel ne change pas.
- **Nouveau style visuel doux :** paramètres, menus, messages, fenêtre de mise à jour et recherche partagent le même style, avec cartes arrondies et icônes teintées.
- **Fenêtre des paramètres réorganisée :** Général, Apparence, Comportement, Raccourcis clavier et Confidentialité, avec listes déroulantes, défilement au clavier et un lien pour rétablir chaque réglage modifié.
- **Menu d'une zone réorganisé :** le clic droit range les actions par intention dans un menu compact, aux sous-menus instantanés.
- **Fenêtre des filtres repensée :** Filtrer les fichiers explique les filtres et liste ceux qui sont actifs, chacun retirable d'un ✕.
- **Réorganisation des icônes en direct :** pendant un glisser, les autres icônes glissent vers leur nouvelle place.
- **Sélection des icônes plus naturelle :** elle s'efface quand une icône s'ouvre ou qu'on clique ailleurs, et Ctrl + rectangle l'étend au lieu de la remplacer.
- **Performances améliorées :** le texte se dessine plus vite, les vignettes sont réutilisées, la configuration n'est écrite que si elle change et le mode « garder sur le Bureau » ne travaille plus à vide.

### Corrections

- **Plantages corrigés :** Trier maintenant sur un raccourci qui n'est pas un jeu, un clic sur un nom dans une zone très étroite ou une sélection dans une petite note ne ferment plus l'appli.
- **Gels sur le réseau corrigés :** un portail, un raccourci ou un dépôt venant d'un partage hors ligne n'attend plus le réseau.
- **Clic droit accéléré :** sur les raccourcis et programmes, il est aussi rapide que dans l'Explorateur (il prenait jusqu'à 0,3 s de plus avec une carte NVIDIA).
- **Configuration mieux protégée :** une sauvegarde verrouillée ne bloque plus l'enregistrement ni n'est remplacée par du vide, une configuration perdue est signalée, et les imports n'épinglent plus d'anciens fichiers.
- **Mode « garder sur le Bureau » fiabilisé :** une activation coupée par une déconnexion se termine au démarrage suivant, et les raccourcis du Bureau public ne bougent plus quand le mode est désactivé.
- **Rangement automatique corrigé :** un fichier arrivé pendant un rangement est rangé ensuite, un dossier en cours de copie attend la fin, et un fichier sorti d'une zone vers le Bureau y reste.
- **Annulation (Ctrl+Z) corrigée :** elle n'annule plus une action plus ancienne après un déplacement fait par Windows ou un rangement automatique, garde l'onglet affiché et rend la bonne casse à un nom.
- **Fichiers mieux protégés :** un dossier en lecture seule ou personnalisé garde ses réglages en changeant de disque, un nom finissant par un point vise le bon fichier, et les copies interrompues sont nettoyées.
- **Raccourcis clavier corrigés :** AltGr ne déclenche plus de raccourcis, et Maj+F10 ou la touche Menu ouvrent le menu de l'icône sélectionnée, sinon celui de la zone.
- **Mode confidentialité corrigé :** les noms restent masqués après un aperçu, tout comme l'image d'un glisser et la case de renommage.
- **Fonction Tout masquer fiabilisée :** les icônes du Bureau reviennent après un arrêt brutal, et Tout masquer survit à un redémarrage de l'Explorateur, une déconnexion ou une mise à jour.
- **Position des zones corrigée :** une zone hors de tout écran revient à l'écran, une zone ouverte au survol se replie sous une fenêtre, et une zone sans titre en haut de l'écran ne laisse plus de vide.
- **Textes coupés corrigés (125 à 175 %) :** messages et paramètres affichent leurs textes en entier, et une longue liste d'erreurs garde ses boutons à l'écran.
- **Dossier ouvert dans une zone corrigé :** Ouvrir le dossier ouvre ce dossier, et un dépôt sur la barre y arrive.
- **Corrections diverses :** Ouvrir l'emplacement et Changer d'icône suivent les raccourcis à arguments, une icône système déposée sur une note ne disparaît plus, fermer la mise à jour pendant le téléchargement annule l'installation, les noms réservés par Windows sont refusés, et la recherche ignore plus d'accents.
