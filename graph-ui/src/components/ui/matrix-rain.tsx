/*
 * Matrix rain from the componentry registry (@componentry/matrix-rain),
 * adapted for MCP Drift:
 *  - the glyph colour comes from a CSS custom property (the atlas phosphor by
 *    default) instead of a `.dark` class this app never sets;
 *  - the column count follows the canvas when it is resized;
 *  - nothing animates under `prefers-reduced-motion`, and drawing pauses
 *    while the tab is hidden, so the welcome backdrop costs nothing when no
 *    one is looking at it.
 */
import { useEffect, useRef } from "react"
import { cn } from "@/lib/utils"

interface MatrixRainProps {
    className?: string
    fontSize?: number
    /** Milliseconds between frames. */
    speed?: number
    /** Any CSS colour; custom properties such as `var(--atlas-phosphor)` resolve against the canvas. */
    color?: string
    /** Fade strength per frame, 0..1. Lower leaves longer trails. */
    fade?: number
}

const GLYPHS = "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ0123456789{}()<>=;:"

export function MatrixRain({
    className,
    fontSize = 15,
    speed = 55,
    color = "var(--atlas-phosphor)",
    fade = 0.07,
}: MatrixRainProps) {
    const canvasRef = useRef<HTMLCanvasElement>(null)

    useEffect(() => {
        const canvas = canvasRef.current
        if (!canvas || typeof ResizeObserver === "undefined") return
        if (globalThis.matchMedia?.("(prefers-reduced-motion: reduce)").matches) return
        let ctx: CanvasRenderingContext2D | null = null
        try { ctx = canvas.getContext("2d") } catch { ctx = null }
        if (!ctx) return

        canvas.style.color = color
        const ink = getComputedStyle(canvas).color || "#33ff99"
        let drops: number[] = []
        const resize = (): void => {
            const scale = globalThis.devicePixelRatio || 1
            canvas.width = Math.max(1, Math.floor(canvas.offsetWidth * scale))
            canvas.height = Math.max(1, Math.floor(canvas.offsetHeight * scale))
            ctx.setTransform(scale, 0, 0, scale, 0, 0)
            const columns = Math.ceil(canvas.offsetWidth / fontSize)
            drops = Array.from({ length: columns }, (_, i) => drops[i] ?? Math.floor(Math.random() * -40))
        }
        resize()
        const observer = new ResizeObserver(resize)
        observer.observe(canvas)

        const draw = (): void => {
            if (document.hidden) return
            ctx.globalCompositeOperation = "destination-out"
            ctx.fillStyle = `rgba(0, 0, 0, ${fade})`
            ctx.fillRect(0, 0, canvas.offsetWidth, canvas.offsetHeight)
            ctx.globalCompositeOperation = "source-over"
            ctx.font = `${fontSize}px ui-monospace, SFMono-Regular, Menlo, monospace`
            ctx.fillStyle = ink
            for (let i = 0; i < drops.length; i++) {
                const y = (drops[i] ?? 0) * fontSize
                if (y > 0) ctx.fillText(GLYPHS[Math.floor(Math.random() * GLYPHS.length)] ?? "0", i * fontSize, y)
                if (y > canvas.offsetHeight && Math.random() > 0.975) drops[i] = 0
                drops[i] = (drops[i] ?? 0) + 1
            }
        }
        const timer = setInterval(draw, speed)
        return () => {
            clearInterval(timer)
            observer.disconnect()
        }
    }, [fontSize, speed, color, fade])

    return <canvas ref={canvasRef} aria-hidden="true" className={cn("block size-full", className)} />
}
