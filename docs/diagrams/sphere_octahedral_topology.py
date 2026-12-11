#!/usr/bin/env python3
"""Build a labelled illustration of the SphereOctahedral atlas topology.

This is a standalone documentation drawing. It does not link against the game.
"""

from pathlib import Path as FilePath

import numpy as np
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.patheffects as pe
from matplotlib.colors import to_rgb
from matplotlib.patches import (
    Polygon,
    Circle,
    FancyArrowPatch,
    FancyBboxPatch,
    Arc,
)
from matplotlib.path import Path

# ---------------------------------------------------------------------------
# Palette / typography
# ---------------------------------------------------------------------------

BG = "#f6f4ed"
CARD = "#fffdf8"
INK = "#21303c"
MUTED = "#5f6d79"
FAINT = "#b9b4a8"
GRID = "#8f8a7d"

NORTH = ["#e7a23c", "#f0b75c", "#d98c2c", "#f4c777"]
SOUTH = ["#3d8fa8", "#62aec2", "#2f7b92", "#7fc2cf"]

CUT = "#c94f5c"
EQUATOR = "#24465e"
SEAM = "#b07d3a"

LIGHT = np.array([-0.38, 0.66, 0.75])
LIGHT = LIGHT / np.linalg.norm(LIGHT)

plt.rcParams.update(
    {
        "font.family": "DejaVu Sans",
        "axes.unicode_minus": False,
        "mathtext.fontset": "dejavusans",
    }
)

HALO = [pe.withStroke(linewidth=3.2, foreground=BG)]


# ---------------------------------------------------------------------------
# Projection maths
# ---------------------------------------------------------------------------


def uv_to_oct(u, v):
    u = np.asarray(u, dtype=float)
    v = np.asarray(v, dtype=float)
    s = np.abs(u) + np.abs(v)
    h = 1.0 - s
    sx = np.where(u < 0.0, -1.0, 1.0)
    sz = np.where(v < 0.0, -1.0, 1.0)
    qx = np.where(h >= 0.0, u, (1.0 - np.abs(v)) * sx)
    qz = np.where(h >= 0.0, v, (1.0 - np.abs(u)) * sz)
    return np.stack([qx, h, qz], axis=-1)


def uv_to_sphere(u, v):
    q = uv_to_oct(u, v)
    n = np.linalg.norm(q, axis=-1, keepdims=True)
    return q / np.maximum(n, 1e-12)


def rotation(yaw_deg, pitch_deg):
    y = np.radians(yaw_deg)
    p = np.radians(pitch_deg)
    ry = np.array(
        [
            [np.cos(y), 0.0, np.sin(y)],
            [0.0, 1.0, 0.0],
            [-np.sin(y), 0.0, np.cos(y)],
        ]
    )
    rx = np.array(
        [
            [1.0, 0.0, 0.0],
            [0.0, np.cos(p), -np.sin(p)],
            [0.0, np.sin(p), np.cos(p)],
        ]
    )
    return rx @ ry


def camera(points, rot):
    return np.asarray(points) @ rot.T


def mix_shade(hex_color, brightness):
    rgb = np.array(to_rgb(hex_color))
    # A soft, slightly warm ambient makes the flat faces read as paper.
    out = rgb * (0.62 + 0.38 * brightness)
    out = out + np.array([0.035, 0.030, 0.020]) * brightness
    return np.clip(out, 0.0, 1.0)


# ---------------------------------------------------------------------------
# Mesh helpers
# ---------------------------------------------------------------------------

E = np.array(
    [
        [1.0, 0.0],  # +X
        [0.0, 1.0],  # +Z
        [-1.0, 0.0],  # -X
        [0.0, -1.0],  # -Z
    ]
)


def faces():
    out = []
    for i in range(4):
        a = E[i]
        b = E[(i + 1) % 4]
        # North: centre + the two equatorial vertices of this octant.
        out.append(
            {
                "kind": "N",
                "idx": i,
                "uv": np.array([[0.0, 0.0], a, b]),
                "color": NORTH[i],
            }
        )
        # South: the two equatorial vertices + the square corner.
        corner = a + b
        out.append(
            {
                "kind": "S",
                "idx": i,
                "uv": np.array([a, b, corner]),
                "color": SOUTH[i],
            }
        )
    return out


FACES = faces()


def face_normal_oct(uv_tri):
    pts = uv_to_oct(uv_tri[:, 0], uv_tri[:, 1])
    n = np.cross(pts[1] - pts[0], pts[2] - pts[0])
    n = n / max(np.linalg.norm(n), 1e-12)
    if np.dot(n, pts.mean(axis=0)) < 0:
        n = -n
    return n


def bary_grid(tri, step):
    """Triangulate a UV triangle with a barycentric lattice."""
    a, b, c = tri
    n = max(1, int(round(1.0 / step)))
    pts = {}
    for i in range(n + 1):
        for j in range(n + 1 - i):
            pts[(i, j)] = a + (i / n) * (b - a) + (j / n) * (c - a)
    tris = []
    for i in range(n):
        for j in range(n - i):
            tris.append([pts[(i, j)], pts[(i + 1, j)], pts[(i, j + 1)]])
            if i + j <= n - 2:
                tris.append(
                    [pts[(i + 1, j)], pts[(i + 1, j + 1)], pts[(i, j + 1)]]
                )
    return tris


def draw_surface(
    ax,
    rot,
    scale,
    center,
    space="oct",
    subdivisions=2,
    zorder=2,
    outline=False,
):
    """Draw the octahedron or sphere, with flat-shaded atlas octants."""
    mapper = uv_to_oct if space == "oct" else uv_to_sphere
    items = []
    for f in FACES:
        # Face normal for visibility and flat shading.
        uv_tri = f["uv"]
        pts = mapper(uv_tri[:, 0], uv_tri[:, 1])
        n = np.cross(pts[1] - pts[0], pts[2] - pts[0])
        n = n / max(np.linalg.norm(n), 1e-12)
        centroid = pts.mean(axis=0)
        if np.dot(n, centroid) < 0:
            n = -n
        n_cam = rot @ n
        if n_cam[2] <= 0.0:
            continue

        if space == "oct":
            shades = [float(np.dot(n, LIGHT))] * 1
            tris = [uv_tri]
        else:
            tris = bary_grid(uv_tri, 1.0 / subdivisions)
            shades = None

        for tri in tris:
            tri = np.asarray(tri, dtype=float)
            p = mapper(tri[:, 0], tri[:, 1])
            c = p.mean(axis=0)
            if space == "sphere":
                nn = c / max(np.linalg.norm(c), 1e-12)
                shade = float(np.dot(nn, LIGHT))
                if (rot @ nn)[2] <= 0.0:
                    continue
            else:
                nn = n
                shade = float(np.dot(nn, LIGHT))
            col = mix_shade(f["color"], 0.35 + 0.65 * max(0.0, shade))
            pc = camera(p, rot)
            xy = np.column_stack(
                [center[0] + scale * pc[:, 0], center[1] + scale * pc[:, 1]]
            )
            depth = float(pc[:, 2].mean())
            items.append((depth, xy, col))

    items.sort(key=lambda item: item[0])
    for _, xy, col in items:
        ax.add_patch(
            Polygon(
                xy,
                closed=True,
                facecolor=col,
                edgecolor=col,
                linewidth=0.35,
                zorder=zorder,
            )
        )

    if outline:
        ax.add_patch(
            Circle(
                center,
                scale * 0.995,
                facecolor="none",
                edgecolor=INK,
                linewidth=1.0,
                alpha=0.22,
                zorder=zorder + 0.05,
            )
        )


def face_visible(rot, uv_tri, space="oct"):
    mapper = uv_to_oct if space == "oct" else uv_to_sphere
    pts = mapper(uv_tri[:, 0], uv_tri[:, 1])
    n = np.cross(pts[1] - pts[0], pts[2] - pts[0])
    n = n / max(np.linalg.norm(n), 1e-12)
    if np.dot(n, pts.mean(axis=0)) < 0:
        n = -n
    return (rot @ n)[2] > 0.0


def draw_face_edges(ax, rot, scale, center, space="oct", zorder=5):
    mapper = uv_to_oct if space == "oct" else uv_to_sphere

    def segment(p, q, color=INK, lw=1.6, alpha=0.65, style="-"):
        t = np.linspace(0.0, 1.0, 64)[:, None]
        pts = p[None, :] * (1.0 - t) + q[None, :] * t
        p3 = mapper(pts[:, 0], pts[:, 1])
        pc = camera(p3, rot)
        xy = np.column_stack(
            [center[0] + scale * pc[:, 0], center[1] + scale * pc[:, 1]]
        )
        if space == "sphere":
            vis = pc[:, 2] > 0.01
            start = None
            for i, v in enumerate(vis):
                if v and start is None:
                    start = i
                if (not v or i == len(vis) - 1) and start is not None:
                    end = i if (not v) else i + 1
                    if end - start > 1:
                        ax.plot(
                            xy[start:end, 0],
                            xy[start:end, 1],
                            color=color,
                            lw=lw,
                            alpha=alpha,
                            solid_capstyle="round",
                            zorder=zorder,
                        )
                    start = None
        else:
            ax.plot(
                xy[:, 0],
                xy[:, 1],
                color=color,
                lw=lw,
                alpha=alpha,
                linestyle=style,
                solid_capstyle="round",
                zorder=zorder,
            )

    # Equator cycle.
    for i in range(4):
        segment(E[i], E[(i + 1) % 4])
    # Poles to the four equatorial vertices.
    for i in range(4):
        segment(np.array([0.0, 0.0]), E[i])
        segment(np.array([0.0, -1.0]), E[i])


def draw_oct_edges(ax, rot, scale, center, zorder=6):
    edge_faces = {}
    for fi, f in enumerate(FACES):
        tri = f["uv"]
        for a, b in ((0, 1), (1, 2), (2, 0)):
            key = tuple(sorted([tuple(np.round(tri[a], 6)), tuple(np.round(tri[b], 6))]))
            edge_faces.setdefault(key, []).append(fi)

    def visible_face(fi):
        return face_visible(rot, FACES[fi]["uv"], "oct")

    for key, fis in edge_faces.items():
        vis = any(visible_face(fi) for fi in fis)
        p = np.array(key[0], dtype=float)
        q = np.array(key[1], dtype=float)
        p3 = uv_to_oct(p[0], p[1])
        q3 = uv_to_oct(q[0], q[1])
        pc = camera(np.array([p3, q3]), rot)
        xy = np.column_stack(
            [center[0] + scale * pc[:, 0], center[1] + scale * pc[:, 1]]
        )
        ax.plot(
            xy[:, 0],
            xy[:, 1],
            color=INK,
            lw=1.7 if vis else 1.1,
            alpha=0.72 if vis else 0.14,
            linestyle="-" if vis else (0, (4, 3)),
            solid_capstyle="round",
            zorder=zorder if vis else zorder - 0.2,
        )


def face_grid_segments(tri, step=0.25):
    """Return iso-u / iso-v segments clipped to a UV triangle."""
    tri = np.asarray(tri, dtype=float)
    path = Path(tri)
    out = []
    umin, umax = tri[:, 0].min(), tri[:, 0].max()
    vmin, vmax = tri[:, 1].min(), tri[:, 1].max()
    for fixed_u in np.arange(
        np.ceil(umin / step) * step, umax + 1e-9, step
    ):
        vs = np.linspace(vmin - 0.001, vmax + 0.001, 240)
        pts = np.column_stack([np.full_like(vs, fixed_u), vs])
        mask = path.contains_points(pts, radius=1e-9)
        idx = np.where(mask)[0]
        if idx.size > 1:
            out.append((pts[idx[0]], pts[idx[-1]]))
    for fixed_v in np.arange(
        np.ceil(vmin / step) * step, vmax + 1e-9, step
    ):
        us = np.linspace(umin - 0.001, umax + 0.001, 240)
        pts = np.column_stack([us, np.full_like(us, fixed_v)])
        mask = path.contains_points(pts, radius=1e-9)
        idx = np.where(mask)[0]
        if idx.size > 1:
            out.append((pts[idx[0]], pts[idx[-1]]))
    return out


def draw_grid_on_faces(
    ax, rot, scale, center, space="oct", step=0.25, zorder=4
):
    mapper = uv_to_oct if space == "oct" else uv_to_sphere
    for f in FACES:
        if not face_visible(rot, f["uv"], space):
            continue
        for p, q in face_grid_segments(f["uv"], step):
            if space == "oct":
                p3 = mapper(p[0], p[1])
                q3 = mapper(q[0], q[1])
                pc = camera(np.array([p3, q3]), rot)
                xy = np.column_stack(
                    [
                        center[0] + scale * pc[:, 0],
                        center[1] + scale * pc[:, 1],
                    ]
                )
                ax.plot(
                    xy[:, 0],
                    xy[:, 1],
                    color="white",
                    lw=0.75,
                    alpha=0.40,
                    solid_capstyle="round",
                    zorder=zorder,
                )
            else:
                t = np.linspace(0.0, 1.0, 30)[:, None]
                pts = p[None, :] * (1.0 - t) + q[None, :] * t
                p3 = mapper(pts[:, 0], pts[:, 1])
                pc = camera(p3, rot)
                xy = np.column_stack(
                    [
                        center[0] + scale * pc[:, 0],
                        center[1] + scale * pc[:, 1],
                    ]
                )
                vis = pc[:, 2] > 0.01
                start = None
                for i, v in enumerate(vis):
                    if v and start is None:
                        start = i
                    if (not v or i == len(vis) - 1) and start is not None:
                        end = i if (not v) else i + 1
                        if end - start > 1:
                            ax.plot(
                                xy[start:end, 0],
                                xy[start:end, 1],
                                color="white",
                                lw=0.7,
                                alpha=0.34,
                                solid_capstyle="round",
                                zorder=zorder,
                            )
                        start = None


def draw_equator(ax, rot, scale, center, space="oct", zorder=8):
    mapper = uv_to_oct if space == "oct" else uv_to_sphere
    for i in range(4):
        p = E[i]
        q = E[(i + 1) % 4]
        t = np.linspace(0.0, 1.0, 80)[:, None]
        uv = p[None, :] * (1.0 - t) + q[None, :] * t
        p3 = mapper(uv[:, 0], uv[:, 1])
        pc = camera(p3, rot)
        xy = np.column_stack(
            [center[0] + scale * pc[:, 0], center[1] + scale * pc[:, 1]]
        )
        if space == "sphere":
            vis = pc[:, 2] > 0.01
            start = None
            for k, v in enumerate(vis):
                if v and start is None:
                    start = k
                if (not v or k == len(vis) - 1) and start is not None:
                    end = k if (not v) else k + 1
                    if end - start > 1:
                        ax.plot(
                            xy[start:end, 0],
                            xy[start:end, 1],
                            color=EQUATOR,
                            lw=2.2,
                            alpha=0.85,
                            solid_capstyle="round",
                            zorder=zorder,
                        )
                    start = None
        else:
            adjacent = [2 * i, 2 * i + 1]
            if any(face_visible(rot, FACES[fi]["uv"], "oct") for fi in adjacent):
                ax.plot(
                    xy[:, 0],
                    xy[:, 1],
                    color=EQUATOR,
                    lw=2.2,
                    alpha=0.85,
                    solid_capstyle="round",
                    zorder=zorder,
                )


def draw_face_labels(ax, rot, scale, center, space="oct", zorder=18):
    mapper = uv_to_oct if space == "oct" else uv_to_sphere
    for f in FACES:
        if not face_visible(rot, f["uv"], space):
            continue
        p = mapper(f["uv"][:, 0], f["uv"][:, 1]).mean(axis=0)
        if space == "sphere":
            p = p / max(np.linalg.norm(p), 1e-12)
            if (rot @ p)[2] < 0.16:
                continue
        pc = rot @ p
        x = center[0] + scale * pc[0]
        y = center[1] + scale * pc[1]
        ax.text(
            x,
            y,
            f"{f['kind']}{f['idx']}",
            ha="center",
            va="center",
            fontsize=8.2,
            weight="bold",
            color=INK,
            alpha=0.80,
            zorder=zorder,
            path_effects=[pe.withStroke(linewidth=2.0, foreground="white")],
        )


def label3d(
    ax,
    point,
    text,
    rot,
    scale,
    center,
    dx=0.0,
    dy=0.0,
    fontsize=11,
    color=INK,
    weight="bold",
    ha="center",
    va="center",
    zorder=20,
    halo=True,
    **kw,
):
    pc = rot @ np.asarray(point, dtype=float)
    x = center[0] + scale * pc[0] + dx
    y = center[1] + scale * pc[1] + dy
    ax.text(
        x,
        y,
        text,
        ha=ha,
        va=va,
        fontsize=fontsize,
        color=color,
        weight=weight,
        zorder=zorder,
        path_effects=HALO if halo else None,
        **kw,
    )


# ---------------------------------------------------------------------------
# Panel furniture
# ---------------------------------------------------------------------------


def setup_panel(ax, title, caption):
    # The grid cell is about 1.5:1, so these limits keep an equal-aspect
    # drawing inside the box without matplotlib resizing the axes and
    # invalidating the title/caption placement below.
    ax.set_xlim(-2.475, 2.475)
    ax.set_ylim(-1.80, 1.50)
    ax.set_aspect("equal")
    ax.axis("off")
    ax.set_facecolor("none")
    ax.text(
        0.025,
        0.975,
        title,
        transform=ax.transAxes,
        ha="left",
        va="top",
        fontsize=16.5,
        weight="bold",
        color=INK,
        zorder=50,
    )
    ax.text(
        0.025,
        0.022,
        caption,
        transform=ax.transAxes,
        ha="left",
        va="bottom",
        fontsize=9.9,
        color=MUTED,
        linespacing=1.35,
        zorder=50,
    )


def add_cards(fig, axes):
    for ax in axes:
        pos = ax.get_position()
        pad = 0.006
        card = FancyBboxPatch(
            (pos.x0 - pad, pos.y0 - pad),
            pos.width + 2 * pad,
            pos.height + 2 * pad,
            boxstyle="round,pad=0.003,rounding_size=0.012",
            transform=fig.transFigure,
            facecolor=CARD,
            edgecolor="#e4e0d4",
            linewidth=1.0,
            zorder=-5,
        )
        fig.patches.append(card)


# ---------------------------------------------------------------------------
# Panel 1: atlas
# ---------------------------------------------------------------------------


def draw_atlas(ax, alpha=1.0, lettering=True, grid=True):
    for f in FACES:
        tri = f["uv"]
        ax.add_patch(
            Polygon(
                tri,
                closed=True,
                facecolor=f["color"],
                edgecolor="none",
                alpha=0.94 * alpha,
                zorder=1,
            )
        )
    if grid:
        for g in np.arange(-1.0, 1.001, 0.2):
            ax.plot(
                [g, g],
                [-1.0, 1.0],
                color="white",
                lw=0.55,
                alpha=0.32 * alpha,
                zorder=2,
            )
            ax.plot(
                [-1.0, 1.0],
                [g, g],
                color="white",
                lw=0.55,
                alpha=0.32 * alpha,
                zorder=2,
            )
    # Outer boundary, with the cut seam just outside it.
    ax.add_patch(
        Polygon(
            [[-1, -1], [1, -1], [1, 1], [-1, 1]],
            closed=True,
            facecolor="none",
            edgecolor=INK,
            linewidth=2.1,
            zorder=6,
        )
    )
    ax.add_patch(
        Polygon(
            [[-1.055, -1.055], [1.055, -1.055], [1.055, 1.055], [-1.055, 1.055]],
            closed=True,
            facecolor="none",
            edgecolor=CUT,
            linewidth=1.2,
            linestyle=(0, (4, 3)),
            alpha=0.85,
            zorder=5,
        )
    )
    # Inner diamond: the equator.
    ax.add_patch(
        Polygon(
            [[0, -1], [1, 0], [0, 1], [-1, 0]],
            closed=True,
            facecolor="none",
            edgecolor=EQUATOR,
            linewidth=2.3,
            zorder=7,
        )
    )
    # The four spokes are face folds.
    for p in E:
        ax.plot(
            [0, p[0]],
            [0, p[1]],
            color=EQUATOR,
            lw=1.0,
            alpha=0.55,
            linestyle=(0, (3, 3)),
            zorder=6,
        )
    if lettering:
        for f in FACES:
            c = f["uv"].mean(axis=0)
            ax.text(
                c[0],
                c[1],
                f"{f['kind']}{f['idx']}",
                ha="center",
                va="center",
                fontsize=8.8,
                weight="bold",
                color=INK,
                alpha=0.78,
                zorder=12,
                path_effects=[pe.withStroke(linewidth=2.2, foreground="white")],
            )


def panel_atlas(ax):
    setup_panel(
        ax,
        "1 · Square atlas",
        "The atlas is the octahedron net. The inner diamond is the four\n"
        "northern faces; the four corner triangles are the southern four.\n"
        "The diamond edge |u|+|v| = 1 is the equator.",
    )
    draw_atlas(ax)
    # centre
    ax.add_patch(Circle((0, 0), 0.035, color=INK, zorder=15))
    ax.text(
        0,
        0.10,
        "North Pole",
        ha="center",
        va="bottom",
        fontsize=10.2,
        weight="bold",
        color=INK,
        zorder=16,
        path_effects=HALO,
    )
    # side midpoints
    side_labels = ["$+X$", "$+Z$", "$-X$", "$-Z$"]
    offsets = [(0.17, 0.0), (0.0, 0.18), (-0.17, 0.0), (0.0, -0.18)]
    for p, txt, off in zip(E, side_labels, offsets):
        ax.add_patch(
            Circle(p, 0.030, facecolor="white", edgecolor=EQUATOR, lw=1.8, zorder=15)
        )
        ax.text(
            p[0] + off[0],
            p[1] + off[1],
            txt,
            ha="center",
            va="center",
            fontsize=9.5,
            weight="bold",
            color=EQUATOR,
            zorder=16,
            path_effects=HALO,
        )
    # corners
    corner_labels = [(1, 1, 0.11, 0.11), (1, -1, 0.11, -0.11),
                     (-1, 1, -0.11, 0.11), (-1, -1, -0.11, -0.11)]
    for x, z, dx, dz in corner_labels:
        ax.add_patch(
            Circle((x, z), 0.045, facecolor=CARD, edgecolor=EQUATOR, lw=1.6, zorder=15)
        )
        ax.text(
            x + dx,
            z + dz,
            "S",
            ha="center",
            va="center",
            fontsize=10.5,
            weight="bold",
            color=EQUATOR,
            zorder=16,
            path_effects=HALO,
        )

    # equator label, on the lower-right diamond edge
    ax.text(
        0.62,
        -0.40,
        "equator",
        rotation=45,
        ha="center",
        va="center",
        fontsize=9.0,
        color=EQUATOR,
        style="italic",
        zorder=14,
        path_effects=HALO,
    )
    # cut seam callout below the square
    ax.annotate(
        "",
        xy=(-1.06, -1.12),
        xytext=(1.06, -1.12),
        arrowprops=dict(arrowstyle="-", color=CUT, lw=1.2),
        zorder=14,
    )
    ax.text(
        0.0,
        -1.18,
        "outer boundary = cut seams",
        ha="center",
        va="top",
        fontsize=9.0,
        color=CUT,
        weight="bold",
        zorder=16,
        path_effects=HALO,
    )
    # axis glyph, bottom-left margin
    ax.annotate(
        "",
        xy=(-1.72, -1.28),
        xytext=(-2.02, -1.28),
        arrowprops=dict(arrowstyle="-|>", color=MUTED, lw=1.1),
        zorder=14,
    )
    ax.text(-1.68, -1.30, "$x$", fontsize=9.0, color=MUTED, va="center", zorder=14)
    ax.annotate(
        "",
        xy=(-2.02, -1.08),
        xytext=(-2.02, -1.37),
        arrowprops=dict(arrowstyle="-|>", color=MUTED, lw=1.1),
        zorder=14,
    )
    ax.text(-1.98, -1.04, "$z$", fontsize=9.0, color=MUTED, ha="center", zorder=14)


# ---------------------------------------------------------------------------
# Panel 2: octahedron
# ---------------------------------------------------------------------------


def panel_octahedron(ax):
    setup_panel(
        ax,
        "2 · Fold into an octahedron",
        "Fold the four northern faces up around the centre; fold the four\n"
        "southern faces down. The four atlas corners meet at one point —\n"
        "the South Pole. The diamond becomes the equator.",
    )
    rot = rotation(-28, 16)
    scale = 0.92
    center = (0.0, -0.02)
    draw_surface(ax, rot, scale, center, space="oct")
    draw_oct_edges(ax, rot, scale, center)
    draw_equator(ax, rot, scale, center, space="oct")
    draw_grid_on_faces(ax, rot, scale, center, space="oct", step=0.25)
    draw_face_labels(ax, rot, scale, center, space="oct")


    label3d(ax, np.array([0, 1, 0]), "North Pole", rot, scale, center,
            dx=0.0, dy=0.16, fontsize=10.5)
    label3d(ax, np.array([0, -1, 0]), "South Pole", rot, scale, center,
            dx=0.0, dy=-0.16, fontsize=10.5)
    labels = ["$+X$", "$+Z$", "$-X$", "$-Z$"]
    screen_dirs = []
    for p in E:
        p3 = uv_to_oct(p[0], p[1])
        pc = rot @ p3
        v = np.array([pc[0], pc[1]])
        if np.linalg.norm(v) < 0.1:
            v = np.array([0.0, -1.0])
        v = v / np.linalg.norm(v)
        screen_dirs.append(v)
    for p, txt, d in zip(E, labels, screen_dirs):
        label3d(
            ax,
            uv_to_oct(p[0], p[1]),
            txt,
            rot,
            scale,
            center,
            dx=0.22 * d[0],
            dy=0.22 * d[1],
            fontsize=9.5,
            color=EQUATOR,
        )




# ---------------------------------------------------------------------------
# Panel 3: sphere
# ---------------------------------------------------------------------------


def panel_sphere(ax):
    setup_panel(
        ax,
        "3 · Normalize to the sphere",
        "Every octahedron point q is scaled to |q| = 1. The eight flat faces\n"
        "become eight spherical octants; straight atlas lines become arcs.\n"
        "This direction field is what climate, daylight and the preview use.",
    )
    rot = rotation(-28, 16)
    scale = 0.92
    center = (0.0, -0.02)
    draw_surface(ax, rot, scale, center, space="sphere", subdivisions=16, outline=True)
    draw_face_edges(ax, rot, scale, center, space="sphere", zorder=6)
    draw_equator(ax, rot, scale, center, space="sphere", zorder=7)
    draw_grid_on_faces(ax, rot, scale, center, space="sphere", step=0.25, zorder=7.2)
    draw_face_labels(ax, rot, scale, center, space="sphere", zorder=18)


    label3d(ax, np.array([0, 1, 0]), "N", rot, scale, center,
            dx=0.0, dy=0.16, fontsize=11.5)
    label3d(ax, np.array([0, -1, 0]), "S", rot, scale, center,
            dx=0.0, dy=-0.16, fontsize=11.5)
    labels = ["$+X$", "$+Z$", "$-X$", "$-Z$"]
    for p, txt in zip(E, labels):
        p3 = uv_to_sphere(p[0], p[1])
        pc = rot @ p3
        v = np.array([pc[0], pc[1]])
        if np.linalg.norm(v) < 0.1:
            v = np.array([0.0, -1.0])
        v = v / np.linalg.norm(v)
        label3d(
            ax,
            p3,
            txt,
            rot,
            scale,
            center,
            dx=0.20 * v[0],
            dy=0.20 * v[1],
            fontsize=9.0,
            color=EQUATOR,
        )




# ---------------------------------------------------------------------------
# Panel 4: cut the southern seams
# ---------------------------------------------------------------------------


def panel_cut(ax):
    setup_panel(
        ax,
        "4 · Cut the southern seams",
        "The north cap is already a flat diamond. Cut the four edges from\n"
        "the South Pole to the four equatorial vertices, and the southern\n"
        "faces can open outward without tearing the north cap.",
    )
    rot = rotation(-30, -24)
    scale = 0.92
    center = (0.0, 0.02)
    draw_surface(ax, rot, scale, center, space="oct")
    draw_oct_edges(ax, rot, scale, center)
    draw_equator(ax, rot, scale, center, space="oct")
    draw_grid_on_faces(ax, rot, scale, center, space="oct", step=0.25)

    # Highlight the four cut edges S-E_i. The edge S-E_i is shared by the
    # southern faces S_{i-1} and S_i; draw it only if one of them is visible.
    for i, p in enumerate(E):
        p0 = uv_to_oct(0.0, -1.0)
        p1 = uv_to_oct(p[0], p[1])
        pc = camera(np.array([p0, p1]), rot)
        xy = np.column_stack(
            [center[0] + scale * pc[:, 0], center[1] + scale * pc[:, 1]]
        )
        adjacent = [2 * ((i - 1) % 4) + 1, 2 * i + 1]
        visible = any(
            face_visible(rot, FACES[fi]["uv"], "oct") for fi in adjacent
        )
        ax.plot(
            xy[:, 0],
            xy[:, 1],
            color=CUT,
            lw=3.2 if visible else 1.4,
            alpha=0.95 if visible else 0.22,
            linestyle="-" if visible else (0, (4, 3)),
            solid_capstyle="round",
            zorder=12,
        )

    label3d(ax, np.array([0, 1, 0]), "N", rot, scale, center,
            dx=0.0, dy=0.16, fontsize=11.5)
    label3d(ax, np.array([0, -1, 0]), "S", rot, scale, center,
            dx=0.0, dy=-0.16, fontsize=11.5)
    labels = ["$+X$", "$+Z$", "$-X$", "$-Z$"]
    for p, txt in zip(E, labels):
        p3 = uv_to_oct(p[0], p[1])
        pc = rot @ p3
        v = np.array([pc[0], pc[1]])
        if np.linalg.norm(v) < 0.1:
            v = np.array([0.0, -1.0])
        v = v / np.linalg.norm(v)
        label3d(ax, p3, txt, rot, scale, center,
                dx=0.20 * v[0], dy=0.20 * v[1],
                fontsize=9.0, color=EQUATOR)

    ax.text(
        0.78,
        -0.72,
        "4 cuts",
        fontsize=10.0,
        color=CUT,
        weight="bold",
        zorder=25,
        path_effects=HALO,
    )
    ax.annotate(
        "",
        xy=(0.58, -0.52),
        xytext=(0.76, -0.64),
        arrowprops=dict(arrowstyle="-|>", color=CUT, lw=1.4),
        zorder=25,
    )


# ---------------------------------------------------------------------------
# Panel 5: unfold / glue
# ---------------------------------------------------------------------------


def panel_glue(ax):
    setup_panel(
        ax,
        "5 · Unfold and glue",
        "Laid flat, each side of the square is one southern edge folded in\n"
        "half. The two halves are the same physical edge; the four corners\n"
        "are the same physical point. The square has no boundary.",
    )
    # Light faces.
    for f in FACES:
        ax.add_patch(
            Polygon(
                f["uv"],
                closed=True,
                facecolor=f["color"],
                edgecolor="none",
                alpha=0.38,
                zorder=1,
            )
        )

    # Pair colours for the four physical southern edges.
    edge_colors = ["#c94f5c", "#9a5bb5", "#2f8f76", "#b07d3a"]

    # side -> (midpoint, endpoint A, endpoint B, physical edge index)
    sides = [
        (np.array([1.0, 0.0]), np.array([1.0, 1.0]), np.array([1.0, -1.0]), 0),
        (np.array([0.0, 1.0]), np.array([1.0, 1.0]), np.array([-1.0, 1.0]), 1),
        (np.array([-1.0, 0.0]), np.array([-1.0, 1.0]), np.array([-1.0, -1.0]), 2),
        (np.array([0.0, -1.0]), np.array([1.0, -1.0]), np.array([-1.0, -1.0]), 3),
    ]

    for mid, a, b, idx in sides:
        col = edge_colors[idx]
        for p in (a, b):
            ax.plot(
                [mid[0], p[0]],
                [mid[1], p[1]],
                color=col,
                lw=4.0,
                alpha=0.9,
                solid_capstyle="butt",
                zorder=8,
            )
    # Equator diamond.
    ax.add_patch(
        Polygon(
            [[0, -1], [1, 0], [0, 1], [-1, 0]],
            closed=True,
            facecolor="none",
            edgecolor=EQUATOR,
            linewidth=2.2,
            zorder=9,
        )
    )
    # Corners: one identified point.
    for x, z in [(-1, -1), (-1, 1), (1, 1), (1, -1)]:
        ax.add_patch(
            Circle((x, z), 0.055, facecolor=CARD, edgecolor=EQUATOR, lw=2.0, zorder=12)
        )
        ax.add_patch(Circle((x, z), 0.020, color=EQUATOR, zorder=13))
        dx = 0.16 if x > 0 else -0.16
        dz = 0.14 if z > 0 else -0.14
        ax.text(x + dx, z + dz, "S", fontsize=11, weight="bold", color=EQUATOR,
                ha="center", va="center", zorder=14, path_effects=HALO)

    # Side pair labels.
    side_text = [
        (0.93, 0.44, "$S$–$E_0$", 90),
        (0.44, 0.93, "$S$–$E_1$", 0),
        (-0.93, 0.44, "$S$–$E_2$", 90),
        (0.44, -0.93, "$S$–$E_3$", 0),
    ]
    for x, z, txt, rot_txt in side_text:
        ax.text(x, z, txt, fontsize=9.0, color=SEAM, weight="bold",
                rotation=rot_txt, ha="center", va="center", zorder=14,
                path_effects=HALO)




# ---------------------------------------------------------------------------
# Panel 6: infinite unwrapped chart
# ---------------------------------------------------------------------------


def panel_tiling(ax):
    setup_panel(
        ax,
        "6 · The unwrapped chart",
        "Gameplay runs on an infinite tiling of the same canonical atlas.\n"
        "Copies with odd (x+z) parity are drawn rotated 180°, so the chart\n"
        "continues across every seam without a wall or a seam teleport.",
    )

    n = 3
    tile = 0.72
    # Centre the 3x3 patch on the origin.
    x0 = -1.5 * tile
    z0 = -1.5 * tile

    # light tile fills, alternating warmth by parity for readability
    for i in range(n):
        for j in range(n):
            parity = (i + j) % 2
            face = CARD if parity == 0 else "#f1eee4"
            ax.add_patch(
                plt.Rectangle(
                    (x0 + i * tile, z0 + j * tile),
                    tile,
                    tile,
                    facecolor=face,
                    edgecolor=FAINT,
                    linewidth=0.9,
                    zorder=1,
                )
            )

    # seams: every tile edge
    for i in range(n + 1):
        ax.plot([x0 + i * tile, x0 + i * tile], [z0, z0 + n * tile],
                color=FAINT, lw=0.8, zorder=2)
        ax.plot([x0, x0 + n * tile], [z0 + i * tile, z0 + i * tile],
                color=FAINT, lw=0.8, zorder=2)

    def put_in_tile(i, j, lx, lz, text, rot_deg=0, **kw):
        parity = (i + j) % 2
        if parity:
            lx, lz = 1.0 - lx, 1.0 - lz
            rot_deg += 180
        return ax.text(
            x0 + i * tile + lx * tile,
            z0 + j * tile + lz * tile,
            text,
            rotation=rot_deg,
            **kw,
        )

    # Asymmetric F marks: rotation is obvious.
    for i in range(n):
        for j in range(n):
            put_in_tile(
                i,
                j,
                0.30,
                0.62,
                "F",
                fontsize=12.5,
                weight="bold",
                color="#48606f" if (i + j) % 2 == 0 else "#7d94a1",
                ha="center",
                va="center",
                zorder=3,
            )

    # Poles: N at every tile centre, S at every lattice corner.
    for i in range(n):
        for j in range(n):
            cx = x0 + (i + 0.5) * tile
            cz = z0 + (j + 0.5) * tile
            ax.add_patch(Circle((cx, cz), 0.028, color="#d98c2c", zorder=6))
    for i in range(n + 1):
        for j in range(n + 1):
            sx = x0 + i * tile
            sz = z0 + j * tile
            ax.add_patch(Circle((sx, sz), 0.024, facecolor=CARD,
                                edgecolor="#2f7b92", lw=1.6, zorder=6))
    # Equator vertices at every edge midpoint.
    for i in range(n + 1):
        for j in range(n):
            ex = x0 + i * tile
            ez = z0 + (j + 0.5) * tile
            ax.add_patch(plt.Polygon([[ex, ez + 0.025], [ex + 0.025, ez],
                                      [ex, ez - 0.025], [ex - 0.025, ez]],
                                     closed=True, facecolor="#3d8fa8",
                                     edgecolor=CARD, lw=0.6, zorder=6))

    # Straight pole walk: tile centres and corners on the diagonal.
    t = np.linspace(x0, x0 + n * tile, 2)
    ax.plot(t, t, color=CARD, lw=4.2, alpha=0.85, solid_capstyle="round", zorder=8)
    ax.plot(t, t, color=CUT, lw=2.5, alpha=0.9, solid_capstyle="round", zorder=8.1)
    # Arrowheads along the route.
    for frac in (0.10, 0.50, 0.90):
        p = x0 + n * tile * frac
        ax.annotate(
            "",
            xy=(p + 0.11, p + 0.11),
            xytext=(p - 0.03, p - 0.03),
            arrowprops=dict(arrowstyle="-|>", color=CUT, lw=1.5),
            zorder=9,
        )
    # Mark alternating N / S on the route.
    for k in (0, 1, 2):
        p = x0 + (k + 0.5) * tile
        ax.add_patch(Circle((p, p), 0.040, color="#d98c2c", zorder=10))
        ax.text(p + 0.075, p + 0.075, "N", fontsize=8.8, weight="bold",
                color="#a86412", zorder=11, path_effects=HALO)
    for k in (1, 2):
        p = x0 + k * tile
        ax.add_patch(Circle((p, p), 0.038, facecolor=CARD,
                            edgecolor="#2f7b92", lw=1.8, zorder=10))
        ax.text(p - 0.085, p - 0.085, "S", fontsize=8.8, weight="bold",
                color="#1f6477", zorder=11, path_effects=HALO)

    # Highlight one canonical tile.
    ax.add_patch(
        plt.Rectangle(
            (x0 + 1 * tile, z0 + 1 * tile),
            tile,
            tile,
            facecolor="none",
            edgecolor=INK,
            linewidth=1.8,
            zorder=7,
        )
    )

    # Labels in the side margin.
    ax.text(
        1.48,
        0.34,
        "odd copies are the\nsame atlas, rotated 180°",
        fontsize=8.6,
        color="#48606f",
        ha="left",
        va="center",
        zorder=12,
        path_effects=HALO,
    )
    ax.annotate(
        "",
        xy=(x0 + 2.66 * tile, z0 + 1.34 * tile),
        xytext=(1.44, 0.23),
        arrowprops=dict(arrowstyle="-|>", color="#48606f", lw=1.1,
                        connectionstyle="arc3,rad=-0.2"),
        zorder=12,
    )
    ax.text(
        1.48,
        -0.48,
        "one canonical atlas\n(data stored once)",
        fontsize=8.6,
        color=MUTED,
        ha="left",
        va="center",
        zorder=12,
        path_effects=HALO,
    )
    ax.annotate(
        "",
        xy=(x0 + 2.0 * tile, z0 + 1.52 * tile),
        xytext=(1.44, -0.37),
        arrowprops=dict(arrowstyle="-|>", color=MUTED, lw=1.1,
                        connectionstyle="arc3,rad=0.2"),
        zorder=12,
    )
    ax.text(
        x0,
        z0 - 0.10,
        "a straight walk crosses  N → S → N",
        fontsize=8.8,
        color=CUT,
        weight="bold",
        ha="left",
        va="top",
        linespacing=1.3,
        zorder=12,
        path_effects=HALO,
    )


# ---------------------------------------------------------------------------
# Figure
# ---------------------------------------------------------------------------


def main():
    fig = plt.figure(figsize=(21.0, 12.0), dpi=200, facecolor=BG)

    gs = fig.add_gridspec(
        2,
        3,
        left=0.030,
        right=0.970,
        top=0.882,
        bottom=0.128,
        wspace=0.075,
        hspace=0.16,
    )
    ax1 = fig.add_subplot(gs[0, 0])
    ax2 = fig.add_subplot(gs[0, 1])
    ax3 = fig.add_subplot(gs[0, 2])
    ax4 = fig.add_subplot(gs[1, 0])
    ax5 = fig.add_subplot(gs[1, 1])
    ax6 = fig.add_subplot(gs[1, 2])

    panel_atlas(ax1)
    panel_octahedron(ax2)
    panel_sphere(ax3)
    panel_cut(ax4)
    panel_glue(ax5)
    panel_tiling(ax6)

    add_cards(fig, [ax1, ax2, ax3, ax4, ax5, ax6])

    # Header.
    fig.text(
        0.032,
        0.962,
        "SphereOctahedral world topology",
        fontsize=29,
        weight="bold",
        color=INK,
        ha="left",
        va="top",
    )
    fig.text(
        0.032,
        0.925,
        "Square atlas  →  octahedron  →  sphere, and the infinite unwrapped chart used by gameplay",
        fontsize=14.2,
        color=MUTED,
        ha="left",
        va="top",
    )
    fig.text(
        0.968,
        0.958,
        "Anymalsima · projection v1",
        fontsize=10.5,
        color=MUTED,
        ha="right",
        va="top",
    )

    # Separator lines.
    fig.add_artist(
        plt.Line2D([0.030, 0.970], [0.905, 0.905], color="#ddd8ca", lw=1.0,
                   transform=fig.transFigure)
    )

    # Footer: formula block.
    formula = (
        r"$u = 2x/N - 1,\quad v = 2z/N - 1$"
        "\n"
        r"north ($|u|+|v|\leq 1$):  $q=(u,\;1-|u|-|v|,\;v)$"
        "\n"
        r"south ($|u|+|v|>1$):  $q=((1-|v|)\,sgn\,u,\;1-|u|-|v|,\;(1-|u|)\,sgn\,v)$"
        "\n"
        r"sphere direction:  $q/|q|$"
    )
    fig.text(
        0.032,
        0.103,
        formula,
        fontsize=9.2,
        color=INK,
        ha="left",
        va="top",
        linespacing=1.42,
    )
    fig.text(
        0.032,
        0.022,
        "Sphere worlds are square (N = 128R tiles); torus worlds keep the rectangular wrapped atlas. "
        "At an equatorial vertex the chart keeps two signed images of one canonical tile.",
        fontsize=8.5,
        color=MUTED,
        ha="left",
        va="bottom",
    )

    # Footer legend, two columns.
    legend_columns = [
        (0.500, [(NORTH[0], "north faces"), (SOUTH[0], "south faces"),
                 (EQUATOR, "equator / fold")]),
        (0.665, [(CUT, "cut seam"), (SEAM, "glued edge")]),
    ]
    sw = 0.011
    sh = 0.012
    for lx, items in legend_columns:
        for k, (col, label) in enumerate(items):
            y = 0.104 - k * 0.023
            fig.add_artist(
                plt.Rectangle(
                    (lx, y - sh / 2),
                    sw,
                    sh,
                    transform=fig.transFigure,
                    facecolor=col,
                    edgecolor="none",
                    clip_on=False,
                )
            )
            fig.text(
                lx + sw + 0.006,
                y,
                label,
                fontsize=8.8,
                color=MUTED,
                ha="left",
                va="center",
            )

    fig.text(
        0.968,
        0.022,
        "Reference: docs/handoff/sphere-world.md",
        fontsize=8.6,
        color=MUTED,
        ha="right",
        va="bottom",
    )

    out = FilePath(__file__).resolve().with_suffix(".png")
    fig.savefig(out, dpi=200, facecolor=BG, bbox_inches=None)
    print(out)


if __name__ == "__main__":
    main()
