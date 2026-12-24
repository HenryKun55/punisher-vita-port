/* The text of the port's menu pages in the languages the game ships: the columns
 * of its strings.tbl (English, German = English in the release, French, Spanish,
 * Italian), and the port's Brazilian Portuguese (data/lang, shim/src/lang.c). Where the game already has the words (action names, ON/OFF,
 * Restore Default Settings, Back...) they are read from its own string table,
 * as it loaded it for the language; the port's own words are below, written
 * here in UTF-8 and handed out in Latin-1 like the game's (its fonts are
 * Latin-1). The language is the one the game started with (settings language). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "menu_text.h"
#include "pad_input.h"
#include "text_glyphs.h"
#include "runtime.h"
#include "settings.h"

/* The game's string table: char * per id (f_004DD530), count at 0x7EEB64. */
#define GAME_STRINGS 0x7EDAC8u
#define GAME_STRING_COUNT 0x7EEB64u

/* One row per English text, one column per language (MENU_LANG_*); a column
 * left out (NULL) shows the English. A new language: a MENU_LANG_ value in
 * menu_text.h, its case in menu_language(), and its column in every row. */
typedef struct Text {
    const char *t[MENU_LANGS];
} Text;

static const Text texts[] = {
    /* pages */
    { { "DISPLAY", "AFFICHAGE", "PANTALLA", "SCHERMO", "TELA" } },
    { { "GRAPHICS", "GRAPHISMES", "GRÁFICOS", "GRAFICA", "GRÁFICOS" } },
    { { "SOUND", "SON", "SONIDO", "SUONO", "SOM" } },
    { { "GENERAL", "GÉNÉRAL", "GENERAL", "GENERALE", "GERAL" } },
    { { "RECOMP", "RECOMP", "RECOMP", "RECOMP", "RECOMP" } },
    { { "RESTART", "REDÉMARRER", "REINICIAR", "RIAVVIO", "REINICIAR" } },
    /* display */
    { { "Display mode", "Mode d'affichage", "Modo de pantalla", "Modalità schermo", "Modo de exibição" } },
    { { "Width", "Largeur", "Ancho", "Larghezza", "Largura" } },
    { { "Height", "Hauteur", "Alto", "Altezza", "Altura" } },
    { { "Game resolution", "Résolution du jeu", "Resolución del juego", "Risoluzione del gioco", "Resolução do jogo" } },
    { { "Render resolution %", "Résolution de rendu %", "Resolución de render %", "Risoluzione render %", "Resolução 3D %" } },
    { { "Widescreen", "Écran large", "Panorámico", "Panoramico", "Tela larga" } },
    { { "HUD", "ATH", "HUD", "HUD", "HUD" } },
    { { "Screen corners", "Coins de l'écran", "Esquinas de la pantalla", "Angoli dello schermo", "Cantos da tela" } },
    { { "4:3 middle", "4:3 au centre", "4:3 en el centro", "4:3 al centro", "4:3 no meio" } },
    { { "Menus", "Menus", "Menús", "Menu", "Menus" } },
    { { "Full screen", "Plein écran", "Pantalla completa", "Schermo intero", "Tela cheia" } },
    { { "Subtitles", "Sous-titres", "Subtítulos", "Sottotitoli", "Legendas" } },
    { { "Wide", "Larges", "Anchos", "Larghi", "Largas" } },
    { { "HUD margin %", "Marge de l'ATH %", "Margen del HUD %", "Margine HUD %", "Margem do HUD %" } },
    { { "Wide view culling", "Élimination à la vue large", "Descarte con vista amplia", "Culling vista ampia", "Recorte na visão larga" } },
    { { "Field of view %", "Champ de vision %", "Campo de visión %", "Campo visivo %", "Campo de visão %" } },
    { { "V-Sync", "Synchro verticale", "Sincronía vertical", "Sincronia verticale", "V-Sync" } },
    { { "Max frame rate", "Images par seconde max.", "Fotogramas máx.", "Fotogrammi max.", "Limite de quadros" } },
    { { "FPS counter", "Compteur d'images", "Contador de FPS", "Contatore FPS", "Contador de FPS" } },
    { { "Windowed", "Fenêtré", "Ventana", "Finestra", "Janela" } },
    { { "Borderless", "Sans bordure", "Sin bordes", "Senza bordi", "Sem borda" } },
    { { "Fullscreen", "Plein écran", "Pantalla completa", "Schermo intero", "Tela cheia" } },
    { { "Auto", "Auto", "Auto", "Auto", "Auto" } },
    { { "Game (120)", "Jeu (120)", "Juego (120)", "Gioco (120)", "Jogo (120)" } },
    { { "Unlocked", "Illimité", "Sin límite", "Illimitato", "Sem limite" } },
    /* graphics */
    { { "MSAA", "MSAA", "MSAA", "MSAA", "MSAA" } },
    { { "Post anti-aliasing", "Anticrénelage", "Suavizado", "Anti-aliasing", "Antisserrilhado pós" } },
    { { "Anisotropic filtering", "Filtrage anisotrope", "Filtro anisotrópico", "Filtro anisotropico", "Filtro anisotrópico" } },
    { { "Ambient occlusion", "Occlusion ambiante", "Oclusión ambiental", "Occlusione ambientale", "Oclusão ambiente" } },
    { { "AO strength %", "Intensité occlusion %", "Intensidad oclusión %", "Intensità occlusione %", "Força da oclusão %" } },
    { { "Sharpen %", "Netteté %", "Nitidez %", "Nitidezza %", "Nitidez %" } },
    { { "Low-res textures (game)", "Textures basse résolution", "Texturas de baja resolución", "Texture a bassa risoluzione", "Texturas leves (jogo)" } },
    { { "Extra brightness %", "Luminosité extra %", "Brillo extra %", "Luminosità extra %", "Brilho extra %" } },
    { { "Texture replacement", "Remplacement des textures", "Sustitución de texturas", "Sostituzione texture", "Substituir texturas" } },
    { { "Texture dumping", "Export des textures", "Volcado de texturas", "Esportazione texture", "Salvar texturas" } },
    /* controller */
    { { "Button layout", "Disposition des touches", "Disposición de botones", "Disposizione tasti", "Esquema de botões" } },
    { { "Aim sensitivity X %", "Sensibilité en visée X %", "Sensibilidad apuntando X %", "Sensibilità mirando X %", "Sensib. mirando X %" } },
    { { "Aim sensitivity Y %", "Sensibilité en visée Y %", "Sensibilidad apuntando Y %", "Sensibilità mirando Y %", "Sensib. mirando Y %" } },
    { { "Response curve", "Courbe de réponse", "Curva de respuesta", "Curva di risposta", "Curva de resposta" } },
    { { "Linear", "Linéaire", "Lineal", "Lineare", "Linear" } },
    { { "Classic", "Classique", "Clásica", "Classica", "Clássica" } },
    { { "Exponential", "Exponentielle", "Exponencial", "Esponenziale", "Exponencial" } },
    { { "Look sensitivity X %", "Sensibilité caméra X %", "Sensibilidad vista X %", "Sensibilità visuale X %", "Sensib. da câmera X %" } },
    { { "Look sensitivity Y %", "Sensibilité caméra Y %", "Sensibilidad vista Y %", "Sensibilità visuale Y %", "Sensib. da câmera Y %" } },
    { { "Invert look X", "Inverser visée X", "Invertir vista X", "Inverti visuale X", "Inverter câmera X" } },
    { { "Invert look Y", "Inverser visée Y", "Invertir vista Y", "Inverti visuale Y", "Inverter câmera Y" } },
    { { "Gyro aim", "Visée gyroscope", "Apuntado con giroscopio", "Mira con giroscopio", "Mira com giroscópio" } },
    { { "While aiming", "En visant", "Al apuntar", "Mentre miri", "Ao mirar" } },
    { { "Always", "Toujours", "Siempre", "Sempre", "Sempre" } },
    { { "Gyro sensitivity %", "Sensibilité gyroscope %", "Sensibilidad giroscopio %", "Sensibilità giroscopio %", "Sensib. do giroscópio %" } },
    { { "Invert gyro X", "Inverser gyroscope X", "Invertir giroscopio X", "Inverti giroscopio X", "Inverter giroscópio X" } },
    { { "Invert gyro Y", "Inverser gyroscope Y", "Invertir giroscopio Y", "Inverti giroscopio Y", "Inverter giroscópio Y" } },
    { { "Left stick dead zone %", "Zone morte stick gauche %", "Zona muerta stick izq. %", "Zona morta levetta sx %", "Zona morta analóg. esq. %" } },
    { { "Right stick dead zone %", "Zone morte stick droit %", "Zona muerta stick der. %", "Zona morta levetta dx %", "Zona morta analóg. dir. %" } },
    { { "Swap sticks", "Inverser les sticks", "Intercambiar sticks", "Scambia levette", "Trocar analógicos" } },
    { { "Front touch", "Écran tactile", "Pantalla táctil", "Touch anteriore", "Toque na tela" } },
    { { "Rear touch", "Pavé tactile arrière", "Panel táctil trasero", "Touch posteriore", "Toque traseiro" } },
    { { "Southpaw", "Gaucher", "Zurdo", "Mancino", "Canhoto" } },
    { { "Custom", "Personnalisée", "Personalizada", "Personalizzata", "Personalizado" } },
    { { "Pause menu", "Menu pause", "Menú de pausa", "Menu di pausa", "Menu de pausa" } },
    { { "Move", "Déplacement", "Moverse", "Movimento", "Mover" } },
    { { "Look / aim", "Regarder / viser", "Mirar / apuntar", "Visuale / mira", "Olhar / mirar" } },
    { { "Press a button for", "Appuyez sur une touche pour", "Pulsa un botón para", "Premi un tasto per", "Aperte um botão para" } },
    { { "Hold L, R or SELECT with a button for a combination.",
      "Maintenez L, R ou SELECT avec une touche pour une combinaison.",
      "Mantén L, R o SELECT con un botón para una combinación.",
      "Tieni premuto L, R o SELECT con un tasto per una combinazione.",
      "Segure L, R ou SELECT com um botão para uma combinação." } },
    { { "Change", "Changer", "Cambiar", "Cambia", "Mudar" } },
    { { "Rebind", "Réassigner", "Reasignar", "Riassegna", "Reatribuir" } },
    { { "Not set", "Aucune", "Ninguno", "Nessuno", "Nenhum" } },
    { { "Rear", "Arrière", "Trasero", "Retro", "Traseiro" } },
    /* the language names, shown as they are written in it */
    { { "Portugues (BR)", "Português (BR)", "Português (BR)", "Português (BR)", "Português (BR)" } },
    /* sound */
    { { "Master volume %", "Volume général %", "Volumen general %", "Volume generale %", "Volume geral %" } },
    { { "Movie volume %", "Volume des vidéos %", "Volumen de vídeos %", "Volume filmati %", "Volume dos vídeos %" } },
    { { "Output device", "Sortie audio", "Salida de audio", "Uscita audio", "Saída de áudio" } },
    { { "Default", "Par défaut", "Predeterminado", "Predefinito", "Padrão" } },
    /* general */
    { { "Language", "Langue", "Idioma", "Lingua", "Idioma" } },
    { { "Skip intro", "Passer l'intro", "Saltar la intro", "Salta l'intro", "Pular introdução" } },
    { { "Gore", "Gore", "Gore", "Gore", "Gore" } },
    { { "Original", "Original", "Original", "Originale", "Original" } },
    { { "Gore patch", "Gore patch", "Parche de gore", "Gore patch", "Gore patch" } },
    { { "Mods", "Mods", "Mods", "Mod", "Mods" } },
    { { "Pause on focus loss", "Pause en arrière-plan", "Pausa en segundo plano", "Pausa in background", "Pausar em segundo plano" } },
    /* restart */
    { { "Restart the game to apply", "Redémarrez le jeu pour appliquer", "Reinicia el juego para aplicar",
      "Riavvia il gioco per applicare",
      "Reinicie o jogo para aplicar" } },
    { { "Some changes apply when the game starts again.", "Certains changements s'appliquent au prochain démarrage.",
    { { "Execution filter", "Filtre d'exécution", "Filtro de ejecución", "Filtro esecuzioni", "Filtro das execuções" } },
    { { "Black & white", "Noir et blanc", "Blanco y negro", "Bianco e nero", "Preto e branco" } },
    { { "Colour", "Couleur", "Color", "Colore", "Colorido" } },
      "Algunos cambios se aplican al volver a iniciar el juego.",
      "Alcune modifiche si applicano al prossimo avvio del gioco.",
      "Algumas mudanças valem quando o jogo for reiniciado." } },
    { { "RESTART NOW", "REDÉMARRER MAINTENANT", "REINICIAR AHORA", "RIAVVIA ORA", "REINICIAR AGORA" } },
    { { "LATER", "PLUS TARD", "MÁS TARDE", "PIÙ TARDI", "DEPOIS" } },
    /* the controller's buttons in the game's texts */
    { { "Cross", "Croix", "Equis", "Croce", "X" } },
    { { "Circle", "Rond", "Círculo", "Cerchio", "Círculo" } },
    { { "Square", "Carré", "Cuadrado", "Quadrato", "Quadrado" } },
    { { "Triangle", "Triangle", "Triángulo", "Triangolo", "Triângulo" } },
    { { "Up", "Haut", "Arriba", "Su", "Cima" } },
    { { "Down", "Bas", "Abajo", "Giù", "Baixo" } },
    { { "Left", "Gauche", "Izquierda", "Sinistra", "Esquerda" } },
    { { "Right", "Droite", "Derecha", "Destra", "Direita" } },
    { { "Left stick", "Stick gauche", "Stick izquierdo", "Levetta sinistra", "Analógico esq." } },
    { { "Right stick", "Stick droit", "Stick derecho", "Levetta destra", "Analógico dir." } },
    { { "Rear top left", "Arrière haut gauche", "Trasero arriba izq.", "Retro in alto a sinistra", "Traseiro sup. esq." } },
    { { "Rear top right", "Arrière haut droite", "Trasero arriba der.", "Retro in alto a destra", "Traseiro sup. dir." } },
    { { "Rear bottom left", "Arrière bas gauche", "Trasero abajo izq.", "Retro in basso a sinistra", "Traseiro inf. esq." } },
    { { "Rear bottom right", "Arrière bas droite", "Trasero abajo der.", "Retro in basso a destra", "Traseiro inf. dir." } },
    { { "Screen top left", "Écran haut gauche", "Pantalla arriba izq.", "Schermo in alto a sinistra", "Tela sup. esq." } },
    { { "Screen top right", "Écran haut droite", "Pantalla arriba der.", "Schermo in alto a destra", "Tela sup. dir." } },
    /* The controller's sentences in the game's texts: {MOVE} and {LOOK} become
     * the sticks' pictures (text_glyphs.h). The pt-BR column is #18's. */
    { { "Use {MOVE} to move around. Use {LOOK} to look around",
        "{MOVE} pour vous déplacer. {LOOK} pour regarder.",
        "Utiliza {MOVE} para desplazarte y {LOOK} para mirar alrededor.",
        "Usa {MOVE} per muoverti. Usa {LOOK} per guardarti intorno.",
        "Use {MOVE} para se mover. Use {LOOK} para olhar ao redor" } },
    { { "Move {LOOK}", "Déplacer {LOOK}", "Mover {LOOK}", "Muovi {LOOK}", "Mova {LOOK}" } },
    /* strings.tbl 35, 36, 38, 325 (the PS2's), 497, 500 (the PC's interrogations),
     * 724: with the controller (menu_text_pad_strings) */
    { { "No controller found. Connect a controller and press {START} to continue.",
        "Aucune manette détectée. Connectez une manette et appuyez sur {START} pour continuer.",
        "No se ha encontrado ningún mando. Conecta un mando y pulsa {START} para continuar.",
        "Nessun controller rilevato. Collega un controller e premi {START} per continuare.",
        "Nenhum controle encontrado. Conecte um controle e aperte {START} para continuar." } },
    { { "No controller found in controller port %s. Connect a controller and press {START} to continue.",
        "Pas de manette dans le port de manette N°%s. Connectez une manette et appuyez sur {START} pour continuer.",
        "No se ha encontrado ningún mando en el puerto de mando %s. Conecta un mando y pulsa {START} para continuar.",
        "Nessun controller rilevato nell'ingresso controller %s. Collega un controller e premi {START} per continuare.",
        "Nenhum controle encontrado na porta %s. Conecte um controle e aperte {START} para continuar." } },
    { { "Please reconnect the controller to controller port %d and press {START} to continue.",
        "Reconnecter la manette dans le port de manette %d et appuyez sur {START} pour continuer.",
        "Vuelve a conectar el mando en el puerto de mando %d y pulsa {START} para continuar.",
        "Ricollega il controller alla porta del controller %d e premi {START} per continuare.",
        "Reconecte o controle à porta %d e aperte {START} para continuar." } },
    { { "Press {START}", "Appuyer sur {START}", "Pulsa {START}", "Premi {START}", "Aperte {START}" } },
    { { "Control the interrogation by moving {LOOK} up and down",
        "Diriger l'interrogatoire en déplaçant {LOOK} vers le haut/bas",
        "Controla el interrogatorio moviendo {LOOK} hacia arriba y hacia abajo",
        "Controlla l'interrogatorio muovendo {LOOK} su e giù",
        "Controle o interrogatório movendo {LOOK} para cima e para baixo" } },
    { { "Use {MOVE} to pick an interrogation method.",
        "Utiliser {MOVE} pour choisir type d'interrogatoire.",
        "Utiliza {MOVE} para seleccionar un método de interrogatorio.",
        "Usa {MOVE} per scegliere un metodo di interrogatorio.",
        "Use {MOVE} para escolher como interrogar." } },
    { { "controller", "manette", "mando", "controller", "controle" } },
    { { "Restarting...", "Redémarrage...", "Reiniciando...", "Riavvio...", "Reiniciando..." } },
};
#define N_TEXTS ((int)(sizeof(texts) / sizeof(texts[0])))

/* UTF-8 -> Latin-1 (the game's font), in a ring of buffers. */
static const char *latin1(const char *s)
{
    static char ring[16][160];
    static int next;
    char *out = ring[next++ & 15];
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && n + 1 < sizeof(ring[0])) {
        unsigned c = *p++;
        if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) {
            c = ((c & 0x1Fu) << 6) | (*p++ & 0x3Fu);
            if (c > 0xFF)
                c = '?';
        } else if (c >= 0x80) {
            while ((*p & 0xC0) == 0x80)
                p++;
            c = '?';
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    return out;
}

int menu_language(void)
{
    /* the language the string table was set up with: the value at start */
    switch (g_settings.language) {
    case 2: return MENU_LANG_FR;
    case 3: return MENU_LANG_ES;
    case 4: return MENU_LANG_IT;
    case 5: return MENU_LANG_PT;   /* LANG_PT_BR: the port's Brazilian Portuguese */
    default: return MENU_LANG_EN;
    }
}

const char *tr(const char *english)
{
    for (int i = 0; i < N_TEXTS; i++)
        if (!strcmp(texts[i].t[MENU_LANG_EN], english)) {
            const char *t = texts[i].t[menu_language()];
            return latin1(t ? t : english);
        }
    return latin1(english);
}

const char *game_text(int id, const char *fallback)
{
    if (id > 0 && (uint32_t)id <= RD32(GAME_STRING_COUNT)) {
        uint32_t p = RD32(GAME_STRINGS + (uint32_t)id * 4u);
        if (p && p < mem_heap_limit() && g_mem[p])
            return (const char *)(g_mem + p);
    }
    return tr(fallback);
}

void text_upper(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))
            c = (unsigned char)(c - 32);
        d[i] = (char)c;
    }
    d[i] = 0;
}

/* ---- the game's keyboard words with a controller --------------------------
 * With the controller in use (always on the Vita, pad_show_buttons) the game's
 * texts that name keys name its buttons instead: the help tokens
 * ($PRESS_FIRE$...: f_0046D3F0 gives a game action's key name, patched below)
 * and the sentences that name the keyboard and mouse themselves (the
 * string-table slots below, swapped while the controller is in use). */

#define S_MOVE_KEYS 23     /* "Use %s, %s, %s, %s to move around. Use the mouse to look around" */
#define S_PRESS 24         /* "Press %s" */
#define S_ENTER 191        /* "Enter:" (the tutorial boxes' "ENTER: CONTINUE") */
#define S_PRESS_ENTER 324  /* "Press Enter" */
#define S_MOVE_MOUSE 676   /* "Move the mouse" (interrogations) */

const char *button_name(int control)
{
    static const char *const names[PAD_CONTROL_COUNT] = {
        [PAD_CROSS] = "Cross", [PAD_CIRCLE] = "Circle", [PAD_SQUARE] = "Square", [PAD_TRIANGLE] = "Triangle",
        [PAD_L] = "L", [PAD_R] = "R", [PAD_SELECT] = "SELECT", [PAD_START] = "START",
        [PAD_DPAD_UP] = "Up", [PAD_DPAD_DOWN] = "Down", [PAD_DPAD_LEFT] = "Left", [PAD_DPAD_RIGHT] = "Right",
        [PAD_LSTICK_UP] = "Left stick", [PAD_LSTICK_DOWN] = "Left stick", [PAD_LSTICK_LEFT] = "Left stick",
        [PAD_LSTICK_RIGHT] = "Left stick", [PAD_REAR_UL] = "Rear top left", [PAD_REAR_UR] = "Rear top right",
        [PAD_REAR_LL] = "Rear bottom left", [PAD_REAR_LR] = "Rear bottom right", [PAD_FRONT_TL] = "Screen top left",
        [PAD_FRONT_TR] = "Screen top right", [PAD_LB] = "LB", [PAD_RB] = "RB", [PAD_L3] = "L3", [PAD_R3] = "R3",
    };
    if (control < 0 || control >= PAD_CONTROL_COUNT || !names[control])
        return "?";
    return tr(names[control]);
}

void binding_text(int b, char *out, size_t n)
{
    static const int mod_control[PAD_MOD_COUNT] = { -1, PAD_L, PAD_R, PAD_SELECT };
    if (!b) {
        snprintf(out, n, "%s", tr("Not set"));
        return;
    }
    int mod = PAD_BIND_MOD(b);
    if (mod > 0 && mod < PAD_MOD_COUNT) {
        char m[32];
        snprintf(m, sizeof(m), "%s", button_name(mod_control[mod]));
        snprintf(out, n, "%s + %s", m, button_name(PAD_BIND_CONTROL(b)));
    } else {
        snprintf(out, n, "%s", button_name(PAD_BIND_CONTROL(b)));
    }
}

/* The game's action numbers (its controls table, 16 bytes each from +0x28) of
 * the help tokens, and the port's actions doing them on the controller. */
static int pad_action_of_game(int a)
{
    switch (a) {
    case 0x00: return PAD_ACTION_FIRE;
    case 0x01: return PAD_ACTION_ALT_FIRE;
    case 0x1B: return PAD_ACTION_ALT_FIRE;    /* offhand throw: alt fire throws */
    case 0x02: return PAD_ACTION_GRAB;
    case 0x04: return PAD_ACTION_CROUCH;
    case 0x07: return PAD_ACTION_PICKUP;      /* swap weapon */
    case 0x08: return PAD_ACTION_NEXT_WEAPON;
    case 0x09: return PAD_ACTION_PISTOL;
    case 0x0A: return PAD_ACTION_RIFLE;
    case 0x16: return PAD_ACTION_QUICK_KILL;
    case 0x17: return PAD_ACTION_RELEASE;
    case 0x1E: return PAD_ACTION_DODGE;
    case 0x1F: return PAD_ACTION_SLAUGHTER;
    case 0x21: return PAD_ACTION_FINE_AIM;    /* zoom */
    default: return -1;
    }
}

static uint32_t guest_text(uint32_t *slot, const char *s)
{
    if (!*slot)
        *slot = scratch_alloc(192, 4);
    size_t n = strlen(s);
    if (n > 191)
        n = 191;
    memcpy(g_mem + *slot, s, n);
    g_mem[*slot + n] = 0;
    return *slot;
}

/* PATCHES f_0046D3F0: cdecl (controls, action) -> the key name of a game action. */
int pun_key_name(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax;
    if (!pad_show_buttons())
        return 0;
    int a = (int)RD32(esp + 8u);
    char t[96];
    if (a >= 0x0C && a <= 0x0F) {
        text_glyph_expand("{MOVE}", t, sizeof(t));
    } else {
        int pa = pad_action_of_game(a);
        if (pa < 0)
            return 0;
        text_glyph_binding(g_settings.bind[pa], t, sizeof(t));
    }
    static uint32_t buf;
    *ret = ((uint64_t)(esp + 4u) << 32) | guest_text(&buf, t);
    return 1;
}

/* Called every frame (pad_tick): the keyboard sentences in or out. */
void menu_text_pad_strings(void)
{
    static const int ids[] = { S_MOVE_KEYS, S_ENTER, S_PRESS_ENTER, S_MOVE_MOUSE, 35, 36, 38, 325, 497, 500, 724 };
    enum { N = (int)(sizeof(ids) / sizeof(ids[0])) };
    static uint32_t orig[N], ours[N];
    if (RD32(GAME_STRING_COUNT) <= 724u)
        return;   /* the table is not loaded yet */
    int want = pad_show_buttons();
    /* The sentences only change with what they are made from: the language, the sticks' swap,
     * the continue button's binding and the game's own "Press %s" (all read below). Every frame
     * of play went through tr() (a strcmp over the whole table), latin1 and the glyph expansion
     * for the eleven of them (~0.7 ms of mission 0's game thread at 444 MHz); now a sentence
     * already in the table is left alone while that signature holds. */
    static uint32_t last_sig;
    static int sig_valid;
    uint32_t sig = 2166136261u;
    const uint32_t parts[] = { (uint32_t)want, (uint32_t)menu_language(), (uint32_t)(g_settings.swap_sticks != 0),
                               (uint32_t)g_settings.bind[PAD_ACTION_CONTINUE], RD32(GAME_STRINGS + S_PRESS * 4u) };
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); k++)
        sig = (sig ^ parts[k]) * 16777619u;
    const int same = sig_valid && sig == last_sig;
    sig_valid = 1;
    last_sig = sig;
    for (int i = 0; i < N; i++) {
        uint32_t slot = GAME_STRINGS + (uint32_t)ids[i] * 4u, cur = RD32(slot);
        if (!want) {
            if (ours[i] && cur == ours[i])
                WR32(slot, orig[i]);
            continue;
        }
        if (same && ours[i] && cur == ours[i])
            continue;
        char t[192];
        const char *press = (const char *)(g_mem + RD32(GAME_STRINGS + S_PRESS * 4u));
        switch (ids[i]) {
        case S_MOVE_KEYS:
            text_glyph_expand(tr("Use {MOVE} to move around. Use {LOOK} to look around"), t, sizeof(t));
            break;
        case S_ENTER:   /* the boxes come up in play: Enter there is the continue action's */
            text_glyph_expand("{CONTINUE}:", t, sizeof(t));
            break;
        case S_PRESS_ENTER: {
            char fmt[96];
            snprintf(fmt, sizeof(fmt), "%s", press);   /* the game's "Press %s" (Latin-1 already) */
            if (!strstr(fmt, "%s") || strchr(strstr(fmt, "%s") + 2, '%'))
                snprintf(fmt, sizeof(fmt), "%%s");
            char cross[2] = { text_glyph_code(TG_CROSS), 0 };
            snprintf(t, sizeof(t), fmt, cross);
            break;
        }
        case S_MOVE_MOUSE:
            text_glyph_expand(tr("Move {LOOK}"), t, sizeof(t));
            break;
        default: {
            static const struct { int id; const char *en; } more[] = {
                { 35, "No controller found. Connect a controller and press {START} to continue." },
                { 36, "No controller found in controller port %s. Connect a controller and press {START} to continue." },
                { 38, "Please reconnect the controller to controller port %d and press {START} to continue." },
                { 325, "Press {START}" },
                { 497, "Control the interrogation by moving {LOOK} up and down" },
                { 500, "Use {MOVE} to pick an interrogation method." },
                { 724, "controller" },
            };
            t[0] = 0;
            for (size_t m = 0; m < sizeof(more) / sizeof(more[0]); m++)
                if (more[m].id == ids[i])
                    text_glyph_expand(tr(more[m].en), t, sizeof(t));
            break;
        }
        }
        if (cur != ours[i] || strcmp((const char *)(g_mem + ours[i]), t)) {
            if (cur != ours[i])
                orig[i] = cur;
            WR32(slot, guest_text(&ours[i], t));
        }
    }
}

/* The game's texts that name the mouse but are not in the string table (the
 * PC's instructions of the interrogations in env_kills.tbl, English only in the
 * release, and the port's Portuguese for them, shim/src/lang.c): replaced
 * where they are drawn (text_glyphs.c), with the controller in use. Whole
 * phrases, so the text around them (its "@" line breaks) stays. */
static const struct { const char *keyboard, *controller; } phrases[] = {
    { "Use mouse to interrogate.", "Use {LOOK} to interrogate." },
    { "Move the mouse up and", "Move {LOOK} up and" },
    { "Use o mouse para interrogar.", "Use {LOOK} para interrogar." },
    { "Mova o mouse para cima e", "Mova {LOOK} para cima e" },
};

int menu_text_controller_text(const char *in, char *out, size_t n)
{
    if (!pad_show_buttons() || !strstr(in, "ouse"))
        return 0;
    for (size_t i = 0; i < sizeof(phrases) / sizeof(phrases[0]); i++) {
        const char *at = strstr(in, phrases[i].keyboard);
        if (!at)
            continue;
        char sub[64];
        text_glyph_expand(phrases[i].controller, sub, sizeof(sub));
        snprintf(out, n, "%.*s%s%s", (int)(at - in), in, sub, at + strlen(phrases[i].keyboard));
        return 1;
    }
    return 0;
}
