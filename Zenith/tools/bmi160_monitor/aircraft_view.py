"""Project a small, generic RC airframe onto a Tk canvas."""

from math import cos, hypot, radians, sin
import tkinter as tk

from attitude import Attitude, Vector, cross, dot


def difference(a: Vector, b: Vector) -> Vector:
    return tuple(x - y for x, y in zip(a, b))


def unit(vector: Vector) -> Vector:
    magnitude = hypot(*vector)
    return tuple(value / magnitude for value in vector)


def center(points):
    return tuple(sum(axis) / len(points) for axis in zip(*points))


def face(points, inside, color):
    normal = unit(cross(difference(points[1], points[0]), difference(points[2], points[0])))
    if dot(normal, difference(points[0], inside)) < 0:
        normal = tuple(-value for value in normal)
    return points, normal, color


def loft(first_ring, last_ring, color):
    inside = center(first_ring + last_ring)
    faces = [face(first_ring, inside, color), face(last_ring, inside, color)]
    for index in range(len(first_ring)):
        next_index = (index + 1) % len(first_ring)
        sides = (first_ring[index], first_ring[next_index], last_ring[next_index], last_ring[index])
        faces.append(face(sides, inside, color))
    return faces


def slab(points, thickness, color):
    other_side = [tuple(value + offset for value, offset in zip(point, thickness)) for point in points]
    return loft(points, other_side, color)


def fuselage_ring(x, width, height, down=0):
    section = ((-.63, -1), (.63, -1), (1, -.45), (1, .5),
               (.63, 1), (-.63, 1), (-1, .5), (-1, -.45))
    return [(x, y * width, z * height + down) for y, z in section]


def wing_station(side, span, lead, trail, down):
    y = side * span
    return [(lead, y, down), (trail, y, down)]


def airframe():
    white, blue, glass = "#ccddeb", "#45b4c7", "#274f66"
    stations = [fuselage_ring(*parameters) for parameters in (
        (-2.70, .08, .10, -.08), (-1.68, .18, .21, -.04), (-.52, .38, .46, -.01),
        (.88, .41, .43), (1.80, .30, .33), (2.24, .18, .23),
    )]
    model = []
    for first, last in zip(stations, stations[1:]):
        # Omit internal caps, drawn once at the ends of the fuselage.
        model.extend(loft(first, last, white)[2:])
    model.append(face(stations[0], center(stations[1]), blue))
    model.append(face(stations[-1], center(stations[-2]), blue))
    model.extend(loft(fuselage_ring(2.24, .13, .13), fuselage_ring(2.37, .06, .06), blue))
    for side, tip_color in ((-1, "#ee7a70"), (1, "#5ccfa9")):
        root = wing_station(side, .07, .96, -.90, -.24)
        tip_band = wing_station(side, 2.67, .66, -.59, -.40)
        tip = wing_station(side, 3.43, .49, -.48, -.45)
        for first, last, color in ((root, tip_band, white), (tip_band, tip, tip_color)):
            model.extend(slab(first + list(reversed(last)), (0, 0, .105), color))
        tail = wing_station(side, .02, -1.82, -2.62, -.16)
        tail_tip = wing_station(side, 1.23, -2.16, -2.57, -.18)
        model.extend(slab(tail + list(reversed(tail_tip)), (0, 0, .07), white))
    model.extend(slab([(-2.68, -.055, -.13), (-1.67, -.055, -.15),
                       (-2.14, -.055, -.99), (-2.62, -.055, -1.10)], (0, .11, 0), blue))
    model.extend(loft(fuselage_ring(.35, .22, .15, -.38), fuselage_ring(1.34, .14, .045, -.33), glass))
    return model


FACES = airframe()
# Centered aft camera, slightly above the aircraft so the fuselage is visible.
CAMERA = unit((-9, 0, -3.4))
SCREEN_RIGHT = unit(cross(CAMERA, (0, 0, 1)))
SCREEN_UP = cross(CAMERA, SCREEN_RIGHT)
LIGHT = unit((.2, -.4, -1))


def shade(color, intensity):
    channels = (int(color[index:index + 2], 16) for index in (1, 3, 5))
    return "#" + "".join(f"{round(channel * intensity):02x}" for channel in channels)


class AircraftView(tk.Canvas):
    def render(self, attitude: Attitude | None):
        self.delete("all")  # Clears only canvas elements.
        width, height = self.winfo_width(), self.winfo_height()
        if width < 24 or height < 24:
            return
        horizon = .54 * height
        self.create_rectangle(0, 0, width, horizon, fill="#152a3e", outline="")
        self.create_rectangle(0, horizon, width, height, fill="#242735", outline="")
        for line in range(-3, 4):
            self.create_line(width / 2 + line * 14, horizon, width / 2 + line * width / 3,
                             height, fill="#303b4b")
        for fraction in (.11, .28, .52, .84):
            y = horizon + fraction * (height - horizon)
            self.create_line(0, y, width, y, fill="#303b4b")
        self.create_line(0, horizon, width, horizon, fill="#57768a")

        if attitude is None:
            self.create_text(width / 2, height * .43, text="Sin actitud vigente",
                             fill="#c4d5e3", font=("Segoe UI", 11))
            return

        roll, pitch = radians(attitude.roll_deg), radians(attitude.pitch_deg)
        yaw = radians(attitude.yaw_deg)
        cr, sr = cos(roll), sin(roll)
        cp, sp = cos(pitch), sin(pitch)
        cy, sy = cos(yaw), sin(yaw)

        def rotate(point):
            x, y, z = point
            tilted_y = cr * y - sr * z
            tilted_z = sr * y + cr * z
            tilted_x = cp * x + sp * tilted_z
            return cy * tilted_x - sy * tilted_y, sy * tilted_x + cy * tilted_y, -sp * x + cp * tilted_z

        scale = min(width / 7.6, height / 5.6)
        polygons = []
        for vertices, normal, color in FACES:
            points = [rotate(vertex) for vertex in vertices]
            midpoint = center(points)
            facing = rotate(normal)
            eye = difference(tuple(12 * value for value in CAMERA), midpoint)
            if dot(facing, eye) <= 0:
                continue
            screen = []
            for point in points:
                zoom = scale / (1 - dot(point, CAMERA) / 12)
                screen.extend((width / 2 + dot(point, SCREEN_RIGHT) * zoom,
                               height * .48 - dot(point, SCREEN_UP) * zoom))
            painted = shade(color, .64 + .36 * max(0, dot(LIGHT, facing)))
            polygons.append((dot(midpoint, CAMERA), screen, painted))
        for _, coordinates, color in sorted(polygons, key=lambda polygon: polygon[0]):
            self.create_polygon(*coordinates, fill=color, outline="#101e2b", width=1)
