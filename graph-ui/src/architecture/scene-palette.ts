import type { CSSProperties } from 'react';
import { edgeColor, normalizeEdgeType } from '../graph/edge-style';

/**
 * One colour scheme for every Architecture scene: Overview, Routes (Service
 * map and Endpoints), Hotspots, System structure and Behavior.
 *
 * The base is the green of the IDE (styles/tokens.css: --atlas-bg,
 * --atlas-panel, --atlas-line) and the accent of the Overview
 * (spatial-architecture.css). System structure and Behavior had a blue-grey
 * scheme of their own and read like another product. WebGL needs real colour
 * values, so they live here; the labels, panels and source blocks in the DOM
 * read the same values as CSS variables (scenePaletteStyle on the Architecture
 * root), so there is a single table.
 *
 * Relationship hues (graph/edge-style.ts), language tints and the amber of
 * hotspots and routes are encodings, not scenery, and stay as they are. The
 * one exception is the plain call where it is the only kind of line: in
 * Behavior and in the Service map it takes `call` (journeyEdgeColor,
 * container-layout.ts).
 */
export const SCENE_PALETTE = {
    /** Canvas clear colour and the ground of every scene container. */
    background: '#101010',
    gridMajor: '#313131',
    gridMinor: '#202020',
    /** Folder platforms, directory lanes and component lanes. */
    plate: '#6b6b6b',
    plateEdge: '#8a8a8a',
    /** The dark body a box colour is mixed into. */
    body: '#2d2d2d',
    /** A box without its own tint: a group, component or operation. */
    node: '#afafaf',
    remainder: '#a6a68f',
    /** The plain call where it is the only kind of line: Behavior, and the service links of the Service map. */
    call: '#ababab',
    /** Service map: a service built from source, and one that runs a published image. */
    serviceSource: '#aeaeae',
    serviceImage: '#b6a087',
    selected: '#f9f9f9',
    keyLight: '#f3f3f3',
    fillLight: '#a899ff',
    /** Map containers and their inspectors. */
    panel: '#131313',
    panelRaised: '#161616',
    line: '#3b3b3b',
    text: '#e7e7e7',
    muted: '#a4a4a4',
    accent: '#bdbdbd',
    accentStrong: '#cbcbcb',
    accentLine: '#7f7f7f',
    accentBg: '#2a2a2a',
    /** Chips on the map. */
    label: '#161616ed',
    labelBorder: '#434343',
    labelSelected: '#212121',
    labelText: '#e9e9e9',
    labelMuted: '#acacac',
    labelFocus: '#c3c3c3',
    folderLabel: '#a9a9a9',
    edgeLabel: '#141414f5',
    /** Source excerpts beside a scene. */
    code: '#0e0e0e',
    codeLine: '#bdbdbd1f',
} as const;

/**
 * The line colour of a Behavior call. Behavior draws only invocations, so a
 * plain call needs no hue to tell it from imports or usage and takes the
 * green of the scheme; HTTP, async and the other invocation kinds keep their
 * hues. Overview and System structure keep every hue: there calls run beside
 * green usage lines.
 */
export function journeyEdgeColor(type: string, types?: readonly string[]): string {
    const kinds = [...new Set((types?.length ? types : [type]).map(normalizeEdgeType))];
    return kinds.length === 1 && kinds[0] === 'CALLS' ? SCENE_PALETTE.call : edgeColor(type, types);
}

/** The lowest the camera may tilt: a map turned edge-on reads as a flat line. */
export const SCENE_MAX_TILT = Math.PI * 7 / 18;

const variable = (key: string) => `--arch-${key.replace(/[A-Z]/g, letter => `-${letter.toLowerCase()}`)}`;

/** The palette as CSS variables for everything inside the Architecture workspace. */
export function scenePaletteStyle(): CSSProperties {
    return Object.fromEntries(Object.entries(SCENE_PALETTE).map(([key, value]) => [variable(key), value])) as CSSProperties;
}
