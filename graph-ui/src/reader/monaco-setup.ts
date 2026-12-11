/**
 * Monaco, eingebunden als ESM ueber Vite. Kein CDN, kein AMD-Loader.
 *
 * **Warum ESM und nicht der AMD-Weg aus spike/.** Der Spike lud Monaco ueber
 * `loader.js` aus `/node_modules/monaco-editor/min/vs`. Das war fuer einen
 * Wegwerf-Beweis richtig und fuer das Produkt falsch: der ausgelieferte Ordner
 * ist `dist/`, und der Server bettet genau das ein, was dort liegt
 * (scripts/embed-frontend.sh sammelt dist/ per find).
 * Ein AMD-Loader haette verlangt, `min/vs` daneben zu kopieren und den Pfad zur
 * Laufzeit zu raten. Als ESM-Import ist Monaco Teil des Bundles, und was Vite
 * gebaut hat, liegt vollstaendig in dist/.
 *
 * **Die Importpfade sind die von 0.56, nicht die aus der alten Anleitung.**
 * Die Vite-Rezepte im Netz schreiben `monaco-editor/esm/vs/editor/editor.api`.
 * Die `exports`-Tabelle von monaco-editor 0.56 bildet `./*` auf `./esm/vs/*.js`
 * ab, also loest genau dieser Pfad auf `esm/vs/esm/vs/editor/editor.api.js` auf
 * und existiert nicht. Richtig ist `monaco-editor/editor/editor.api`. Geprueft
 * mit `import.meta.resolve`, nicht geraten.
 *
 * **Die Sprachdienste fehlen mit Absicht.** Der volle Einstiegspunkt
 * (`import * as monaco from 'monaco-editor'`) zieht die TypeScript-, JSON-,
 * CSS- und HTML-Sprachdienste mit, also einen Typpruefer in einem Worker. Der
 * wuerde hier ueber eine Datei laufen, die der Server bei 500 Zeilen ABGESCHNITTEN
 * geliefert hat, und rote Wellenlinien unter Code malen, der nur deshalb
 * unvollstaendig aussieht. Eine Lese-Oberflaeche, die Fehler erfindet, ist
 * schlimmer als eine ohne Diagnosen.
 *
 * Deshalb `languages/definitions/register.all` und nicht `languages/register.all`:
 * die aeussere Fassung zieht am Ende ihrer Liste die vier Sprachdienste mit
 * herein, die innere sind nur die 81 Monarch-Definitionen. Faerbung ist damit
 * rein lexikalisch und behauptet nichts. Der Preis ist benannt: JSON hat keine
 * Monarch-Definition, weil seine Faerbung beim Sprachdienst liegt, also
 * erscheint eine .json-Datei ungefaerbt. Ungefaerbt ist ehrlich; falsch
 * unterringelt waere es nicht.
 *
 * Uebrig bleibt genau ein Worker, der Basis-Worker des Editors.
 */

import * as monaco from 'monaco-editor/editor/editor.api';
import 'monaco-editor/languages/definitions/register.all';
import EditorWorker from 'monaco-editor/editor/editor.worker?worker';

/** Der Name des Themes, das aus den Tokens gebaut ist. */
export const ATLAS_THEME = 'atlas-phosphor';

let prepared = false;

/**
 * Die Farben des Editors aus denselben Tokens wie das uebrige Chrome.
 *
 * Monaco kann keine CSS-Variablen lesen, also stehen die Werte hier ein zweites
 * Mal. Das ist die eine Doppelung, die dieses Design sich leistet, und sie
 * steht direkt neben tokens.css, damit sie beim naechsten Griff in die Palette
 * mitwandert.
 */
function defineTheme(): void {
    monaco.editor.defineTheme(ATLAS_THEME, {
        base: 'vs-dark',
        inherit: true,
        rules: [
            { token: '', foreground: 'ededed', background: '000000' },
            { token: 'comment', foreground: '6b6b6b', fontStyle: 'italic' },
            { token: 'keyword', foreground: 'ffffff', fontStyle: 'bold' },
            { token: 'string', foreground: 'a3a3a3' },
            { token: 'number', foreground: 'fbbf24' },
            { token: 'regexp', foreground: 'fbbf24' },
            { token: 'type', foreground: '93c5fd' },
            { token: 'type.identifier', foreground: '93c5fd' },
            { token: 'delimiter', foreground: '737373' },
            { token: 'delimiter.bracket', foreground: '8f8f8f' },
            { token: 'tag', foreground: '93c5fd' },
            { token: 'attribute.name', foreground: 'd4d4d8' },
            { token: 'invalid', foreground: 'f87171' },
        ],
        colors: {
            'editor.background': '#000000',
            'editor.foreground': '#ededed',
            'editorGutter.background': '#000000',
            'editorLineNumber.foreground': '#3f3f3f',
            'editorLineNumber.activeForeground': '#ededed',
            'editor.lineHighlightBackground': '#0a0a0a',
            'editor.lineHighlightBorder': '#0a0a0a',
            'editor.selectionBackground': '#2a2a2a',
            'editor.inactiveSelectionBackground': '#1a1a1a',
            'editorCursor.foreground': '#ffffff',
            'editorWhitespace.foreground': '#1f1f1f',
            'editorIndentGuide.background1': '#161616',
            'editorIndentGuide.activeBackground1': '#2a2a2a',
            'scrollbarSlider.background': '#2a2a2a88',
            'scrollbarSlider.hoverBackground': '#3a3a3acc',
            'scrollbarSlider.activeBackground': '#525252cc',
            'editorOverviewRuler.border': '#000000',
        },
    });
}

/**
 * Monaco einmalig einrichten: Worker anmelden, Theme anlegen.
 *
 * Zweimal aufrufen ist erlaubt und tut beim zweiten Mal nichts. Der Reader wird
 * unter React StrictMode zweimal montiert, und ein zweiter Worker waere ein
 * zweiter Prozess fuer nichts.
 */
export function prepareMonaco(): typeof monaco {
    if (prepared) {
        return monaco;
    }
    // Monaco deklariert `MonacoEnvironment` selbst als globale Variable; hier
    // wird nur zugewiesen. Ein zweites `declare global` haette den Typ neu
    // behauptet, statt den vorhandenen zu benutzen.
    self.MonacoEnvironment = {
        getWorker: () => new EditorWorker(),
    };
    defineTheme();
    prepared = true;
    return monaco;
}

export { monaco };
