"""TALIA Band v4: shorter pod. Parametric B-rep CAD (build123d / OpenCascade).

    uv run --python 3.12 --with build123d --with pyyaml hardware/cad/talia_band_v4.py                 # v4 (default)
    uv run --python 3.12 --with build123d --with pyyaml hardware/cad/talia_band_v4.py --variant v4c   # +1 mm long
    uv run --python 3.12 --with build123d --with pyyaml hardware/cad/talia_band_v4.py --variant v4b   # coin cell
    uv run --python 3.12 --with build123d --with pyyaml hardware/cad/talia_band_v4.py --study         # options only
    options: --sw-depth MM (switch body depth incl. actuator; widens the pod if it does not fit),
             --cell-sink MM (override the caseback cell pocket depth)
    -> hardware/cad/out_v4/ (or out_<variant>/): shell, caseback, button_cap (+ _thin/_thick flange variants),
       light_window, assembly .step, .stl for every part and proxy, mass.json (envelope, masses, interference with
       the real-dimension proxies) and layout.json (positions and stack-ups; read by check_v4_fit.py)

Fit fixes (2026-12-09, changes 1-8):
  * Proxies use the real dimensions in hardware/parts.yaml (Seeed 3D model + OPL KiCad, TinyCircuits, INEED,
    SparkFun SW016), not the earlier stand-ins: XIAO 20.955 x 17.78 x 1.24, USB-C 8.94 x 3.21 overhanging 1.53,
    motor 14.8 +/-0.3 overall, cell 20 x 20 x 5 nominal and +3/+2/+0.5 max.
  * 1. REC window over the real user LED (XIAO-local 2.79, 14.605): round hole for a Ø1.6 window plug, the
       Ø1.5 light pipe butts into a socket under it.  2. Mic grille over the real top port (19.41, 14.43).
  * 3. XIAO lifted 0.5 mm on caseback edge ledges, plus a 2.4 x 0.5 mm caseback channel for the cell leads to the
       BAT pads: 1.1 mm under the BAT pads for the joints and leads, 0.6 mm elsewhere (USB-C leg tails).
  * 4. USB-C opening sized from the real receptacle + 0.15 clearance + 0.2 FDM hole allowance (9.5 x 3.8), and
       raised with the XIAO.
  * 5. Motor proxy 14.8 +/-0.3 overall at the +Y end (weight 0.2 from the corner arc in the worst case), on a
       saddle cradle that raises the axis 0.2 mm (0.3 mm spin clearance to the caseback).
  * 6. Switch beside the XIAO end, body floor at the XIAO underside, caseback pocket under it for the 0.8 mm leg
       stubs and for rear features down to the worst-case depth (sw_leg_depth, 6.75 mm), front cradle rail, cap
       hole + FDM allowance, and thin/nominal/thick cap flanges.
  * 7. Cell lead bend room: v4 sinks the cell 0.6 mm into a caseback pocket (pod stays 29.0 x 42.0 x 7.4);
       v4c instead lengthens the pod 1 mm and leaves 1.5 mm between the cell and the XIAO.
  * 8. Real USB-C overhang 1.53 and PCB 1.24 in the proxies.
  Also: cell bay sized for the maximum width and thickness (crush ribs for big cells, foam shims for small ones),
  shell seat 0.17 mm deeper for the 3M 9474LE tape (caseback flush), interior plan radius decoupled from the
  outside (r_in 1.0), XIAO backed by -X stop posts so the switch reaction goes into the shell.
Units: mm. Axes: X across the wrist (USB-C at -X, button at +X), Y along the strap, Z up (0 = caseback face).
"""
from __future__ import annotations

import argparse
import itertools
import json
import math
from dataclasses import asdict, dataclass, field, replace
from pathlib import Path

import yaml
from build123d import (
    Axis, Box, Compound, Cylinder, FontStyle, Pos, RectangleRounded, Rot, Text, chamfer, export_step,
    export_stl, extrude, fillet,
)

HERE = Path(__file__).resolve().parent
PARTS = {p["id"]: p for p in yaml.safe_load((HERE.parent / "parts.yaml").read_text())["parts"]}


# ------------------------------------------------------------------ parts (real dims: hardware/parts.yaml)
@dataclass(frozen=True)
class Cell:
    key: str
    name: str
    t: float            # thickness (Z), nominal
    w: float            # across the wrist (X), nominal
    l: float            # along the strap (Y), nominal
    mah: float
    source: str
    pcm: float = 2.5    # protection-circuit fold at the lead end (inside the l envelope)
    shape: str = "pouch"  # "pouch" (box) or "coin" (cylinder, w = l = diameter)
    swell: float = 0.3    # growth allowance above the cell (pouch cells swell; steel coin cells do not)
    tol_l: float = 0.0
    tol_w: float = 0.0
    tol_t: float = 0.0
    lead_exit_z: float = 1.0  # lead centre height above the cell's flat (seal) face, est.: confirm on a cell
    corner_r: float = 1.0     # plan corner radius of the deep-drawn pouch cup (est.; a drawn cup cannot be sharp)


_B = PARTS["B"]["dims"]
CELLS = {
    "ada1317": Cell("ada1317", "Adafruit #1317 LiPo 150 mAh", 3.8, 19.75, 26.0, 150,
                    "https://www.adafruit.com/product/1317"),
    # 20 x 20 x 5 mm +/-2 / +/-3 / +/-0.5 (TinyCircuits), 150 mAh, DW01 protection, 3.77 g
    "asr00003": Cell("asr00003", "TinyCircuits ASR00003 LiPo 150 mAh", _B["t"], _B["w"], _B["l"], 150,
                     "https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/2102/ASR00003_Web.pdf",
                     tol_l=_B["tol_l"], tol_w=_B["tol_w"], tol_t=_B["tol_t"]),
    # Varta CoinPower CP 1654 A3 (63165): 16.1 x 5.4 mm, 120 mAh, no internal protection (2014 datasheet)
    "cp1654": Cell("cp1654", "Varta CoinPower CP 1654 A3 120 mAh", 5.4, 16.1, 16.1, 120,
                   "https://datasheet.octopart.com/63165-101-501-Varta-datasheet-62111533.pdf",
                   pcm=0.0, shape="coin", swell=0.1, tol_l=0.1, tol_w=0.1, tol_t=0.1, lead_exit_z=0.5),
    # SparkFun PRT-13853: 4.0 x 15.0 x 25.3 mm incl. PCM, 110 mAh (DTP401525 datasheet); used rotated
    "prt13853": Cell("prt13853", "SparkFun PRT-13853 LiPo 110 mAh", 4.0, 25.3, 15.0, 110,
                     "https://www.sparkfun.com/lithium-ion-battery-110mah.html"),
}

_A = PARTS["A"]["dims"]
XIAO = tuple(_A["pcb"])            # 20.955 x 17.78 x 1.24 (Seeed 3D model + OPL KiCad v1.3)
XIAO_BAY_W = 21.0                  # X allowance for the PCB in the width stack (20.955 + 0.045)
USB_W, USB_H, USB_OH = _A["usb_c"]["w"], _A["usb_c"]["h_above_pcb"], _A["usb_c"]["overhang"]
USB_DEPTH = 7.30                   # receptacle length along X (Seeed 3D model)
USB_LEGS_XL = tuple(_A["usb_shell_legs_x"])
LED_XY, CHG_XY, MIC_XY = tuple(_A["user_led_xy"]), tuple(_A["chg_led_xy"]), tuple(_A["mic_port_xy"])
BATP_XY, BATM_XY, BAT_PAD = tuple(_A["bat_plus_xy"]), tuple(_A["bat_minus_xy"]), tuple(_A["bat_pad"])
SHIELD = _A["shield"]              # x range, y half-width, height (XIAO-local)
PITCH = _A["castellation_pitch"]
LED_DIMS = (1.0, 1.0, 0.4)         # user RGB LED body (est.)
MIC_DIMS = (2.65, 3.5, 0.98)       # MSM261D3526H1CPM 3.5 x 2.65 x 0.98, long side along Y (fits inside the PCB)
TAIL_H = 0.5                       # USB-C shell-leg solder tails below the PCB (0.3-0.5 est.)
JOINT_H = 0.4                      # flat lap joint on a BAT pad

_C = PARTS["C"]["dims"]
SW_FACE_W, SW_FACE_W_TOL = _C["face_w"], 0.3     # 7.4 +/-0.3 (SW016)
SW_H = _C["face_h"]                              # 4.3
SW_ACT = tuple(_C["actuator"])                   # 3.0 x 1.5
SW_ACT_Z = 2.15                                  # actuator centre above the body floor (SW016, scaled; est.)
SW_DEPTH_TOL = 0.1                               # 4.3 +/-0.1 (SW016)
SW_SIG_PITCH, SW_MNT_PITCH = 5.0, 7.0            # leg pitches along Y (SW016)
SW_SIG_DEPTH = 3.3                               # signal legs behind the actuator face (SW016 "L", scaled; est.)
SW_STUB = 0.8                                    # legs cut to 0.8 mm stubs (parts.yaml C)
SW_STUB_D = 1.0                                  # stub + 1.6 mm heat-shrink recovered (0.53 wall) ~ 1.0 OD

_D = PARTS["D"]["dims"]
MOTOR_D, MOTOR_CAN_L = _D["can_d"], _D["can_l"]
MOTOR_L, MOTOR_TOL = _D["overall_l"], _D["overall_tol"]      # 14.8 +/-0.3 overall (INEED drawing)
WEIGHT_R, WEIGHT_L = _D["weight_r"], _D["weight_l"]
MOTOR_SHAFT_L = MOTOR_L - MOTOR_CAN_L - WEIGHT_L              # 0.8 bearing boss + shaft
MODULE = (4.0, 10.0, 3.0)          # driver module heat-shrunk (X, Y, Z), est.
LEAD_OD, LEAD_BEND_R = 0.5, 1.5    # cell lead / Kynar OD and minimum bend radius (3 x OD)

FDM_HOLE = 0.2                     # QIDI X-Max 4, 0.4 mm nozzle: holes print ~0.2 small; added to every hole
FIT_CLR = 0.15                     # functional clearance per side before the FDM allowance
PIPE_D, WIN_D = PARTS["Q"]["dims"]["d"], 1.6     # 1.5 mm PMMA pipe; Ø1.6 window plug
TAPE_T = PARTS["S"]["dims"]["t"]   # 3M 9474LE 0.17 mm on the seat ledge
KAPTON = PARTS["K"]["dims"]["t"]


def hole(d):
    """Printed size for a functional opening of size d (clearance per side + FDM allowance), up to 0.1 mm."""
    return math.ceil((d + 2 * FIT_CLR + FDM_HOLE) * 10 - 1e-6) / 10


@dataclass(frozen=True)
class Variant:
    key: str
    cell: Cell
    wall: float = 1.2
    l_in: float = 39.6           # interior length for the default pod (42.0 overall)
    l_extra: float = 0.0         # v4c: +1.0
    xiao_end_gap: float = 0.6    # XIAO -Y edge to the end wall (sharp PCB corner vs the R 2.0 interior corner)
    lead_gap: float = 0.6        # XIAO +Y edge to the cell's lead end (lead S-bend under the XIAO, R >= 1.5)
    cell_side_gap: float = 0.3   # cell -X face to the wall (corner check against r_in)
    cell_end_gap: float = 0.2    # cell bay end to the +Y wall (cell corner_r vs r_in sets the minimum)
    side_gap: float = 0.6        # XIAO -X edge to the wall (USB-C shell overhangs it to sit in the wall)
    r_plan: float = 3.2          # outside plan radius
    r_in: float = 2.0            # inside plan radius: r_plan - wall keeps the corner walls (and seat skirt) uniform
    col_w: float = 4.75          # switch/motor column: with XIAO_BAY_W sets the interior width
    skin: float = 1.1            # top skin at the crown
    h: float = 7.4
    xiao_lift: float = 0.5       # change 3
    cell_sink: float = 0.6       # change 7 (v4); 0 in v4c
    cell_tape: float = 0.0       # adhesive under the cell (0: RTV dots on the side ribs instead)
    sw_depth: float = 4.3        # switch body incl. actuator (SW016 4.3 +/-0.1)
    sw_leg_depth: float = 6.75   # deepest feature below the body floor, from the actuator face (worst case)
    motor_lift: float = 0.2      # change 5
    note: str = ""


VARIANTS = {
    "v4": Variant("v4", CELLS["asr00003"], note="default: 20 x 20 mm 150 mAh pouch, cell sunk 0.6 mm into the "
                                                "caseback for lead bend room (29.0 x 42.0 x 7.4)"),
    "v4c": Variant("v4c", CELLS["asr00003"], l_extra=1.0, lead_gap=1.5, cell_sink=0.0,
                   note="alternative: pod 1 mm longer, cell flat on the caseback with 1.5 mm lead bend room"),
    "v4b": Variant("v4b", CELLS["cp1654"], l_in=35.7, cell_sink=0.0, h=7.6,
                   note="coin cell (option F): 16 mm 120 mAh coin + external 1S protection (not modelled)"),
}

CB_T, SEAT, GAP = 0.9, 0.6, 0.3
TAPER, CROWN_R, TOP_FILLET, ROOF_FILLET = 3.0, 250.0, 2.1, 0.6
STRAP_W, STRAP_T = 20.0, 1.6
TUN_W, TUN_H = STRAP_W + 0.8, STRAP_T + 0.4
BRIDGE_W, BRIDGE_LEN, BRIDGE_FLOOR = TUN_W + 2.8, 6.0, 0.8
CHANNEL_W, CHANNEL_D = 2.4, 0.5
GRILLE_SLOT, GRILLE_PITCH = 0.5, 1.3   # 0.8 mm ribs between the mic slots (FDM: two perimeters)
RAIL_W = 0.8                           # motor cradle rails
LEDGE_W = 0.6
CRUSH = (0.6, 0.25)                # crush rib width, protrusion into the cell pocket
CAP_PLUG, CAP_FLANGE = (6.0, 2.2), (7.2, 3.0)
CAP_PREGAP, CAP_FLANGE_STEP = 0.05, 0.1


@dataclass
class Geo:
    """Every derived dimension and placement for one variant (also written to layout.json)."""
    v: Variant
    W_IN: float = 0
    L_IN: float = 0
    W: float = 0
    L: float = 0
    H: float = 0
    ROOF: float = 0
    R_IN: float = 0
    Z0: float = 0
    xiao: tuple = ()
    batt: tuple = ()
    batt_dims: tuple = ()
    cell_max: tuple = ()
    cell_bay: dict = field(default_factory=dict)
    col_x: float = 0
    btn: tuple = ()
    btn_dims: tuple = ()
    sw: dict = field(default_factory=dict)
    motor_c: tuple = ()
    motor: dict = field(default_factory=dict)
    module: tuple = ()
    usb_c: tuple = ()
    usb_open: tuple = ()
    btn_c: tuple = ()
    btn_open: tuple = ()
    cap: dict = field(default_factory=dict)
    mic: tuple = ()
    led: tuple = ()
    light: dict = field(default_factory=dict)
    channel: list = field(default_factory=list)
    lead: dict = field(default_factory=dict)
    ledges: list = field(default_factory=list)
    stops: list = field(default_factory=list)
    sw_pocket: tuple = ()
    bridge_y: float = 0
    stack_y: list = field(default_factory=list)
    stack_x: list = field(default_factory=list)


def xl(g, x, y):
    """XIAO-local -> pod XY."""
    return (g.xiao[0] + x, g.xiao[1] + y)


def crown_z(g, x):
    return g.H - CROWN_R + math.sqrt(CROWN_R ** 2 - x ** 2)


def geometry(v: Variant) -> Geo:
    g = Geo(v)
    c = v.cell
    # ---- width: switch column must hold the switch at its max depth + pre-gap + a 0.4 minimum flange
    w_need = v.side_gap + XIAO[0] + 0.1 + v.sw_depth + SW_DEPTH_TOL + CAP_PREGAP + 0.4
    g.W_IN = max(v.side_gap + XIAO_BAY_W + GAP + v.col_w, w_need)
    g.L_IN = v.l_in + v.l_extra
    g.W, g.L = g.W_IN + 2 * v.wall, g.L_IN + 2 * v.wall
    g.R_IN = v.r_in
    g.H = v.h
    g.ROOF = g.H - v.skin
    x0, y0 = -g.W_IN / 2, -g.L_IN / 2
    g.Z0 = CB_T + 0.1 + v.xiao_lift
    g.xiao = (x0 + v.side_gap, y0 + v.xiao_end_gap, g.Z0)
    xiao_x1, xiao_y1 = g.xiao[0] + XIAO[0], g.xiao[1] + XIAO[1]

    # ---- cell bay: datum = -X wall (cell_side_gap) and the lead end; sized for the max W and T
    bay_y0 = xiao_y1 + v.lead_gap
    bay_l = g.L_IN / 2 - v.cell_end_gap - bay_y0
    floor = CB_T - v.cell_sink
    w_max = c.w + c.tol_w
    bay_w = w_max + 0.15
    bay_x0 = x0 + v.cell_side_gap
    g.cell_bay = {"x0": bay_x0, "y0": bay_y0, "w": round(bay_w, 3), "l": round(bay_l, 3), "floor": floor,
                  "sink": v.cell_sink, "tape": v.cell_tape, "t_room": round(g.ROOF - floor - v.cell_tape, 3),
                  "l_accept": round(min(c.l + c.tol_l, bay_l - 0.1), 2), "w_accept": round(min(w_max, bay_w - 0.1), 2),
                  "t_accept": round(min(c.t + c.tol_t, g.ROOF - floor - v.cell_tape - c.swell), 2),
                  "crush_rib": CRUSH}
    g.batt = (bay_x0, bay_y0, floor + v.cell_tape)
    g.batt_dims = (c.w, c.l, c.t)
    g.cell_max = (g.cell_bay["w_accept"], g.cell_bay["l_accept"], g.cell_bay["t_accept"])

    # ---- switch beside the XIAO end (backed by the PCB edge through Kapton), clear of the cell bay in Y
    sw_back = xiao_x1 + 0.1
    tip = sw_back + v.sw_depth
    stub_half = SW_MNT_PITCH / 2 + SW_STUB_D / 2
    ys = min(-1.0, bay_y0 - 0.1 - stub_half - 0.2)
    zf = g.Z0 - 0.05                                   # body floor just under the XIAO underside
    g.col_x = sw_back
    g.btn = (sw_back, ys - SW_FACE_W / 2, zf)
    g.btn_dims = (v.sw_depth, SW_FACE_W, SW_H)
    g.sw = {"back_x": round(sw_back, 3), "tip_x": round(tip, 3), "y": round(ys, 3), "floor_z": round(zf, 3),
            "depth": v.sw_depth, "leg_depth": v.sw_leg_depth, "sig_x": round(tip - SW_SIG_DEPTH, 3),
            "rear_x": round(tip - v.sw_leg_depth + SW_STUB_D / 2, 3), "stub": SW_STUB, "stub_d": SW_STUB_D}
    # leg pocket merges into the cell pocket when there is one (no knife-thin wall between them)
    sp_y1 = bay_y0 + 0.5 if v.cell_sink > 0 else ys + stub_half + 0.2
    g.sw_pocket = (round(tip - v.sw_leg_depth - 0.2, 3), round(tip - 0.3, 3), round(ys - stub_half - 0.2, 3),
                   round(sp_y1, 3), round(CB_T - 0.6, 3))   # x0, x1, y0, y1, floor z
    g.btn_c = (g.W / 2, ys, zf + SW_ACT_Z)
    g.btn_open = (hole(CAP_PLUG[0]), hole(CAP_PLUG[1]))
    flange = g.W_IN / 2 - (tip + CAP_PREGAP)
    g.cap = {"plug": CAP_PLUG, "flange": CAP_FLANGE, "flange_t": round(flange, 3),
             "variants": {"thin": round(flange - CAP_FLANGE_STEP, 3), "nominal": round(flange, 3),
                          "thick": round(flange + CAP_FLANGE_STEP, 3)}, "pregap": CAP_PREGAP}

    # ---- motor at the +Y end: worst-case (15.1) weight 0.2 mm from the corner arc
    mx = g.W_IN / 2 - 0.1 - MOTOR_D / 2
    x_edge = mx + WEIGHT_R
    cx = g.W_IN / 2 - g.R_IN
    y_arc = g.L_IN / 2 - g.R_IN + math.sqrt(max(0.0, g.R_IN ** 2 - (x_edge - cx) ** 2)) if x_edge > cx else g.L_IN / 2
    y_w_max = y_arc - 0.2
    front = y_w_max - (MOTOR_L - MOTOR_CAN_L) - MOTOR_TOL      # can front face
    mz = CB_T + v.motor_lift + MOTOR_D / 2
    g.motor_c = (mx, front - MOTOR_CAN_L + MOTOR_L / 2, mz)
    g.motor = {"can_front_y": round(front, 3), "can_rear_y": round(front - MOTOR_CAN_L, 3),
               "weight_end_max_y": round(y_w_max, 3), "arc_y": round(y_arc, 3), "axis_z": mz,
               "lead_zone": (round(front - MOTOR_CAN_L - LEAD_BEND_R, 3), round(front - MOTOR_CAN_L, 3))}
    # ---- driver module beside the XIAO, -Y end of the column
    mod_y1 = g.btn[1] - SW_FACE_W_TOL / 2 - 0.1
    g.module = (round((sw_back + g.W_IN / 2) / 2, 3), round(mod_y1 - MODULE[1] / 2, 3), CB_T + MODULE[2] / 2)

    # ---- USB-C (real receptacle) and its opening
    usb_z0 = g.Z0 + XIAO[2]
    g.usb_c = (-g.W / 2, g.xiao[1] + XIAO[1] / 2, usb_z0 + USB_H / 2)
    g.usb_open = (hole(USB_W), hole(USB_H))
    # ---- top features over the real mic port and user LED
    g.mic = xl(g, *MIC_XY)
    g.led = xl(g, *LED_XY)
    led_top = g.Z0 + XIAO[2] + LED_DIMS[2]
    win_flange_t, socket = 0.4, 0.0         # pipe butts under the flange (a socket ring would be 0.35 wide)
    g.light = {"hole_d": round(WIN_D + FDM_HOLE, 2), "window_d": WIN_D, "flange_d": 2.4, "flange_t": win_flange_t,
               "socket_d": round(PIPE_D + 0.2, 2), "socket_depth": socket, "pipe_d": PIPE_D,
               "pipe_z0": round(led_top + 0.05, 3), "pipe_z1": round(g.ROOF - win_flange_t + socket, 3),
               "pipe_l": round(g.ROOF - win_flange_t + socket - led_top - 0.05, 2),
               "sleeve_d": 2.1, "top_z": round(crown_z(g, g.led[0]), 3)}
    g.light["sleeve_l"] = round(min(3.0, g.ROOF - win_flange_t - 0.1 - g.light["pipe_z0"]), 2)

    # ---- caseback: XIAO edge ledges, -X stops, lead channel
    lx0, lx1 = g.xiao[0] + 6.0, g.xiao[0] + 17.0
    g.ledges = [(lx0, lx1, g.xiao[1] + 0.1, g.xiao[1] + 0.1 + LEDGE_W),
                (lx0, lx1, xiao_y1 - 0.1 - LEDGE_W, xiao_y1 - 0.1)]
    usb_y0, usb_y1 = g.usb_c[1] - g.usb_open[0] / 2 - 0.3, g.usb_c[1] + g.usb_open[0] / 2 + 0.3
    g.stops = [(x0, g.xiao[0] - 0.1, y0 + g.R_IN, usb_y0), (x0, g.xiao[0] - 0.1, usb_y1, xiao_y1 - 2.4)]
    start = (bay_x0 + 1.8, bay_y0 - 0.3)
    g.channel = [start, xl(g, 2.0, XIAO[1] - 1.4), xl(g, 6.8, XIAO[1] - 4.2), xl(g, 6.8, BATP_XY[1]),
                 xl(g, BATP_XY[0] + 0.8, BATP_XY[1])]
    # ---- cell lead: leaves the lead end at lead_exit_z above the cell floor, must pass under the XIAO edge
    z_exit = g.batt[2] + c.lead_exit_z
    z_lim = g.Z0 - LEAD_OD / 2 - KAPTON
    run = v.lead_gap
    dz = z_exit - z_lim
    r_avail = math.inf if dz <= 0 else (run ** 2 + dz ** 2) / (2 * dz)
    g.lead = {"exit_z": round(z_exit, 3), "under_xiao_z_max": round(z_lim, 3), "run": run, "drop": round(dz, 3),
              "bend_r_avail": None if math.isinf(r_avail) else round(r_avail, 2), "bend_r_min": LEAD_BEND_R,
              "channel_floor": CB_T - CHANNEL_D, "space_under_bat": round(g.Z0 - (CB_T - CHANNEL_D), 3)}
    g.bridge_y = g.L / 2 - 6.0
    g.stack_y = [("wall", v.wall), ("XIAO end gap", v.xiao_end_gap), ("XIAO", XIAO[1]), ("lead gap", v.lead_gap),
                 ("cell bay", round(bay_l, 3)), ("cell end gap", v.cell_end_gap), ("wall", v.wall)]
    g.stack_x = [("wall", v.wall), ("side gap", v.side_gap), ("XIAO", XIAO[0]), ("Kapton gap", 0.1),
                 ("switch", v.sw_depth), ("pre-gap", CAP_PREGAP), ("cap flange", round(flange, 3)), ("wall", v.wall)]
    return g


def rounded_box(x, y, z, r, axis=Axis.Z):
    r = min(r, min(d for d, a in zip((x, y, z), (Axis.X, Axis.Y, Axis.Z)) if a != axis) / 2 - 1e-3)
    return fillet(Box(x, y, z).edges().filter_by(axis), r)


def box_at(x0, x1, y0, y1, z0, z1):
    return Pos((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2) * Box(x1 - x0, y1 - y0, z1 - z0)


def corner_clear(r, gx, gy):
    """Signed clearance of a rectangular corner at (gx, gy) from the walls against an interior radius r."""
    if gx >= r or gy >= r:
        return round(max(gx, gy) - r, 3)
    return round(r - math.hypot(r - gx, r - gy), 3)


def corner_clear_r(r, gx, gy, rc):
    """As corner_clear for a part corner of plan radius rc (rc <= r)."""
    return corner_clear(r - rc, gx, gy) if rc <= 0 else round(corner_clear(r - rc, gx, gy), 3)


def corner_clearance(g: Geo) -> dict:
    r = g.R_IN
    cb = g.cell_bay
    return {
        "xiao -X-Y": corner_clear(r, g.xiao[0] + g.W_IN / 2, g.xiao[1] + g.L_IN / 2),
        "cell (max W, at datum) -X+Y": corner_clear_r(r, cb["x0"] + g.W_IN / 2, g.L_IN / 2 - (cb["y0"] + cb["l_accept"]),
                                                      g.v.cell.corner_r if g.v.cell.shape == "pouch" else 0.0),
        "motor weight +X+Y": round(g.motor["arc_y"] - g.motor["weight_end_max_y"], 3),
        "module +X-Y": corner_clear(r, g.W_IN / 2 - (g.module[0] + MODULE[0] / 2),
                                    (g.module[1] - MODULE[1] / 2) + g.L_IN / 2),
    }


def polyline_solid(pts, w, z0, z1):
    s = None
    for (ax, ay), (bx, by) in zip(pts, pts[1:]):
        ln = math.hypot(bx - ax, by - ay)
        seg = Pos((ax + bx) / 2, (ay + by) / 2, (z0 + z1) / 2) * Rot(0, 0, math.degrees(math.atan2(by - ay, bx - ax))) * \
            Box(ln, w, z1 - z0)
        s = seg if s is None else s + seg
    for (px, py) in pts:
        s += Pos(px, py, (z0 + z1) / 2) * Cylinder(w / 2, z1 - z0)
    return s


# ------------------------------------------------------------------ shell
def make_shell(g: Geo):
    v = g.v
    body = extrude(RectangleRounded(g.W, g.L, v.r_plan), amount=g.H + 2.0, taper=TAPER)
    crown = Pos(0, 0, g.H - CROWN_R) * Rot(90, 0, 0) * Cylinder(CROWN_R, g.L + 40)
    body = body & crown
    body = fillet(body.faces().sort_by(Axis.Z)[-1].edges(), TOP_FILLET)
    body = chamfer(body.faces().sort_by(Axis.Z)[0].edges(), 0.3)

    pocket = extrude(RectangleRounded(g.W_IN, g.L_IN, g.R_IN), amount=g.ROOF)
    pocket = fillet(pocket.faces().sort_by(Axis.Z)[-1].edges(), ROOF_FILLET)
    body -= pocket
    # seat: caseback (CB_T) + adhesive tape -> caseback face flush with the shell bottom
    body -= extrude(RectangleRounded(g.W_IN + 2 * SEAT, g.L_IN + 2 * SEAT, g.R_IN + SEAT), amount=CB_T + TAPE_T)

    ux, uy, uz = g.usb_c
    ow, oh = g.usb_open
    body -= Pos(ux, uy, uz) * rounded_box(v.wall * 4, ow, oh, oh / 2 - 0.05, Axis.X)
    # plug counter-recess, open through the top fillet (the raised USB-C puts the opening top above the fillet's
    # outer edge, so a closed recess left a feathered sliver; this makes it a clean port scoop)
    rz0 = uz - (5.0 + FDM_HOLE) / 2
    body -= Pos(ux - 0.05, uy, (rz0 + g.H + 1.0) / 2) * rounded_box(0.7, 10.6 + FDM_HOLE, g.H + 1.0 - rz0, 2.55, Axis.X)

    bx, by, bz = g.btn_c
    pw, ph = g.btn_open
    body -= Pos(bx, by, bz) * rounded_box(v.wall * 4, pw, ph, ph / 2 - 0.01, Axis.X)
    body -= Pos(bx + 0.05, by, bz) * rounded_box(0.6, 7.6 + FDM_HOLE, 3.6 + FDM_HOLE, 1.89, Axis.X)

    for i in (-1, 0, 1):
        body -= Pos(g.mic[0] + i * GRILLE_PITCH, g.mic[1], g.H) * rounded_box(GRILLE_SLOT, 2.2, 4.0, 0.24)
    body -= Pos(g.led[0], g.led[1], g.H) * Cylinder(g.light["hole_d"] / 2, 4.0)

    try:
        txt = Text("TALIA", font_size=2.1, font="DejaVu Sans", font_style=FontStyle.BOLD)
        body -= Pos(0, g.L / 2 - 8.0, g.H + 0.5) * extrude(txt, amount=-0.58 - 0.08)
    except Exception as exc:
        print("wordmark skipped:", exc)
    return body


# ------------------------------------------------------------------ caseback
def make_caseback(g: Geo):
    v = g.v
    plate = extrude(RectangleRounded(g.W_IN + 2 * SEAT - 0.1, g.L_IN + 2 * SEAT - 0.1, g.R_IN + SEAT - 0.05),
                    amount=CB_T)
    for sy in (-1, 1):
        y = sy * g.bridge_y
        block = Pos(0, y, -(TUN_H + BRIDGE_FLOOR) / 2) * Box(BRIDGE_W, BRIDGE_LEN, TUN_H + BRIDGE_FLOOR)
        block = fillet(block.edges().filter_by(Axis.Y).group_by(Axis.Z)[0], 0.8)
        block = fillet(block.edges().filter_by(Axis.Z), 1.0)
        block -= Pos(0, y, -TUN_H / 2) * Box(TUN_W, BRIDGE_LEN + 2, TUN_H)
        plate += block

    # pockets and channel (cut into the plate only)
    cb = g.cell_bay
    if v.cell_sink > 0:
        plate -= Pos(cb["x0"] + cb["w"] / 2, cb["y0"] + cb["l"] / 2, CB_T - v.cell_sink / 2 + 0.005) * \
            rounded_box(cb["w"], cb["l"], v.cell_sink + 0.01, 0.5)
    plate -= polyline_solid(g.channel, CHANNEL_W, CB_T - CHANNEL_D, CB_T + 0.01)
    sx0, sx1, sy0, sy1, sfl = g.sw_pocket
    plate -= Pos((sx0 + sx1) / 2, (sy0 + sy1) / 2, (sfl + CB_T + 0.01) / 2) * \
        rounded_box(sx1 - sx0, sy1 - sy0, CB_T + 0.01 - sfl, 0.4)

    # crush ribs (cell pocket +X and +Y walls) or, without a pocket, locating tabs at the +X corners
    rw, rp = CRUSH
    ribs = None
    if v.cell_sink > 0:
        x1, y1 = cb["x0"] + cb["w"], cb["y0"] + cb["l"]
        for f in (0.25, 0.75):
            for r in (box_at(x1 - rp, x1 + 0.01, cb["y0"] + f * cb["l"] - rw / 2, cb["y0"] + f * cb["l"] + rw / 2,
                             cb["floor"], CB_T),
                      box_at(cb["x0"] + f * cb["w"] - rw / 2, cb["x0"] + f * cb["w"] + rw / 2, y1 - rp, y1 + 0.01,
                             cb["floor"], CB_T)):
                ribs = r if ribs is None else ribs + r
        plate += ribs
    else:
        x1 = cb["x0"] + cb["w"]
        for yy in (cb["y0"] + 1.0, cb["y0"] + cb["l"] - 2.0):
            plate += box_at(x1, x1 + 0.5, yy, yy + 1.0, CB_T, CB_T + 0.6)
    # XIAO edge ledges (lift) and -X stops (switch reaction path: switch -> PCB edge -> stops -> wall)
    for (a, b, c, d) in g.ledges:
        plate += box_at(a, b, c, d, CB_T - 0.01, g.Z0)
    for (a, b, c, d) in g.stops:
        plate += box_at(a, b, c, d, CB_T - 0.01, g.Z0 + XIAO[2] - 0.2)
    # switch front cradle rail
    sw = g.sw
    plate += box_at(sw["tip_x"] - 0.3, g.W_IN / 2, sw["y"] - SW_FACE_W / 2, sw["y"] + SW_FACE_W / 2,
                    CB_T - 0.01, sw["floor_z"])
    # motor cradle: two flat rails under the can (axis raised motor_lift; can bottom clears the caseback)
    mx, _, mz = g.motor_c
    dx0 = 0.8
    rail_top = mz - math.sqrt((MOTOR_D / 2 + 0.02) ** 2 - dx0 ** 2)
    for sx_ in (-1, 1):
        a, b = sorted((mx + sx_ * dx0, mx + sx_ * (dx0 + RAIL_W)))
        plate += box_at(a, b, g.motor["can_rear_y"] + 0.5, g.motor["can_front_y"] - 0.5, CB_T - 0.01, rail_top)
    try:
        txt = Text("TALIA BAND", font_size=1.3, font="DejaVu Sans")
        zb = -(TUN_H + BRIDGE_FLOOR)
        plate -= Pos(0, -g.bridge_y, zb - 0.01) * Rot(180, 0, 0) * extrude(txt, amount=-0.15)
    except Exception as exc:
        print("caseback text skipped:", exc)
    return plate, ribs


# ------------------------------------------------------------------ small parts
def make_button_cap(g: Geo, flange_t=None):
    """Flush pill cap (outside face at x = 0, pointing +X): plug through the wall + retaining flange whose inner
    face presses the switch actuator (CAP_PREGAP). flange_t defaults to the nominal (layout cap.flange_t)."""
    t = g.cap["flange_t"] if flange_t is None else flange_t
    wall = g.v.wall
    cap = Pos(-wall / 2, 0, 0) * rounded_box(wall, CAP_PLUG[0], CAP_PLUG[1], CAP_PLUG[1] / 2 - 0.01, Axis.X)
    cap += Pos(-wall - t / 2, 0, 0) * rounded_box(t, CAP_FLANGE[0], CAP_FLANGE[1], 1.49, Axis.X)
    return cap


def make_light_window(g: Geo):
    """Clear REC window: Ø1.6 plug flush with the crown + Ø2.4 flange under the roof with a socket for the pipe.
    Origin at the roof underside plane (z = 0 -> ROOF)."""
    L = g.light
    plug_h = L["top_z"] - g.ROOF
    win = Pos(0, 0, plug_h / 2) * Cylinder(L["window_d"] / 2, plug_h)
    win += Pos(0, 0, -L["flange_t"] / 2) * Cylinder(L["flange_d"] / 2, L["flange_t"])
    if L["socket_depth"] > 0:
        win -= Pos(0, 0, -L["flange_t"] + L["socket_depth"] / 2 - 0.005) * Cylinder(L["socket_d"] / 2, L["socket_depth"] + 0.01)
    return win


# ------------------------------------------------------------------ electronics proxies (real dims; fit + renders)
def proxies(g: Geo) -> dict:
    """Groups of solids: {group: {piece: solid}}. Groups are checked for interference as a whole."""
    v = g.v
    xx, xy, xz = g.xiao
    pcb = Pos(xx + XIAO[0] / 2, xy + XIAO[1] / 2, xz + XIAO[2] / 2) * Box(*XIAO)
    pads = None
    for i in range(7):                                   # 7 castellated pads per long edge, 2.54 mm pitch
        px = xx + XIAO[0] / 2 + (i - 3) * PITCH
        for py in (xy, xy + XIAO[1]):
            pcb -= Pos(px, py, xz + XIAO[2] / 2) * Cylinder(0.45, XIAO[2] + 0.2)
            pad = Pos(px, py + (0.75 if py == xy else -0.75), xz + XIAO[2] + 0.02) * Box(1.3, 1.5, 0.04)
            pad -= Pos(px, py, xz + XIAO[2]) * Cylinder(0.45, 0.2)
            pads = pad if pads is None else pads + pad
    top = xz + XIAO[2]
    usb = Pos(xx - USB_OH + USB_DEPTH / 2, xy + XIAO[1] / 2, top + USB_H / 2) * \
        rounded_box(USB_DEPTH, USB_W, USB_H, 1.2, Axis.X)
    shield = box_at(xx + SHIELD["x"][0], xx + SHIELD["x"][1], xy + XIAO[1] / 2 - SHIELD["y_half"],
                    xy + XIAO[1] / 2 + SHIELD["y_half"], top, top + SHIELD["h"])
    mic = Pos(g.mic[0], g.mic[1], top + MIC_DIMS[2] / 2) * Box(*MIC_DIMS)
    mic -= Pos(g.mic[0], g.mic[1], top + MIC_DIMS[2]) * Cylinder(0.1625, 0.2)
    led = Pos(g.led[0], g.led[1], top + LED_DIMS[2] / 2) * Box(*LED_DIMS)
    cx, cy = xl(g, *CHG_XY)
    chg = Pos(cx, cy, top + 0.2) * Box(0.5, 1.0, 0.4)
    imu = Pos(xx + 12.0, xy + XIAO[1] / 2, top + 0.4) * Box(2.5, 3.0, 0.8)       # under the shield (position est.)
    under = None
    for (px, py) in (BATP_XY, BATM_XY):                  # BAT lap joints under the pads
        j = Pos(*xl(g, px, py), xz - JOINT_H / 2) * Box(BAT_PAD[0], BAT_PAD[1], JOINT_H)
        under = j if under is None else under + j
    tails = None
    for lx in USB_LEGS_XL:                               # USB-C shell-leg tails under the PCB
        for dy in (-1, 1):
            t = Pos(*xl(g, lx, XIAO[1] / 2 + dy * (USB_W / 2 - 0.3)), xz - TAIL_H / 2) * Box(0.6, 0.8, TAIL_H)
            tails = t if tails is None else tails + t

    # cell (nominal for renders; max-accepted envelope for the fit check)
    bx, by, bz = g.batt
    cw, cl, ct = g.batt_dims
    pcm = v.cell.pcm
    if v.cell.shape == "coin":
        body = Pos(bx + cw / 2, by + cl / 2, bz + ct / 2) * Cylinder(cw / 2, ct)
        body = fillet(body.edges(), 0.4)
        batt = {"batt": body}
    else:
        body = fillet(Box(cw, cl - pcm, ct).edges().filter_by(Axis.Z), v.cell.corner_r)
        body = fillet(body.faces().sort_by(Axis.Z)[-1].edges() + body.faces().sort_by(Axis.Z)[0].edges(), 0.6)
        body = Pos(bx + cw / 2, by + pcm + (cl - pcm) / 2, bz + ct / 2) * body
        fold = Pos(bx + cw / 2, by + pcm / 2, bz + ct * 0.4) * rounded_box(cw - 1.0, pcm - 0.1, ct * 0.8, 0.4)
        batt = {"batt": body, "batt_pcm": fold}
    mw, ml, mt = g.cell_max
    if v.cell.shape == "pouch":                          # max-accepted cell: drawn-cup corners, 0.5 top/bottom edges
        env = fillet(box_at(bx, bx + mw, by, by + ml, bz, bz + mt).edges().filter_by(Axis.Z), v.cell.corner_r)
        env = fillet(env.faces().sort_by(Axis.Z)[-1].edges(), 0.5)
    else:
        env = Pos(bx + mw / 2, by + mw / 2, bz + mt / 2) * Cylinder(mw / 2, mt)
    env += box_at(bx + 1.0, bx + mw - 1.0, by + 1.0, by + ml - 1.0, bz + mt - 0.01, bz + mt + v.cell.swell)  # swell dome
    # cell lead: from the lead end (exit height) down the channel to the BAT pads
    pts = g.channel
    zc = CB_T - CHANNEL_D + LEAD_OD / 2
    lead = polyline_solid([pts[1], pts[2], pts[3], pts[4]], LEAD_OD, zc - LEAD_OD / 2, zc + LEAD_OD / 2)
    lead += polyline_solid([pts[0], pts[1]], LEAD_OD, zc - LEAD_OD / 2, zc + LEAD_OD / 2)
    batt["batt_lead"] = lead

    sw = g.sw
    sx, sy, sz = g.btn
    dep = v.sw_depth
    sw_body = Pos(sx + (dep - 0.6) / 2, sw["y"], sz + SW_H / 2) * Box(dep - 0.6, SW_FACE_W, SW_H)
    sw_act = Pos(sw["tip_x"] - 0.3, sw["y"], sz + SW_ACT_Z) * Box(0.6, SW_ACT[0], SW_ACT[1])
    stubs = None
    for (px, pitch) in ((sw["sig_x"], SW_SIG_PITCH), (sw["rear_x"], SW_MNT_PITCH)):
        for dy in (-1, 1):
            s = Pos(px, sw["y"] + dy * pitch / 2, sz - SW_STUB / 2) * Cylinder(SW_STUB_D / 2, SW_STUB)
            stubs = s if stubs is None else stubs + s
    # worst-case rear web joining the rear legs to the body (below the body floor, under the XIAO)
    web = box_at(sw["rear_x"] - SW_STUB_D / 2, sx + 0.01, sw["y"] - SW_MNT_PITCH / 2 - 0.5,
                 sw["y"] + SW_MNT_PITCH / 2 + 0.5, sz - 0.3, sz)
    mx, my, mz = g.motor_c
    front, rear = g.motor["can_front_y"], g.motor["can_rear_y"]
    can = Pos(mx, (front + rear) / 2, mz) * Rot(90, 0, 0) * Cylinder(MOTOR_D / 2, MOTOR_CAN_L)
    shaft = Pos(mx, front + MOTOR_SHAFT_L / 2, mz) * Rot(90, 0, 0) * Cylinder(0.4, MOTOR_SHAFT_L)
    w0 = front + MOTOR_SHAFT_L
    mass = Pos(mx, w0 + WEIGHT_L / 2, mz) * Rot(90, 0, 0) * Cylinder(WEIGHT_R, WEIGHT_L)
    mass -= Pos(mx, w0 + WEIGHT_L / 2, mz - WEIGHT_R / 2 - 0.4) * Box(2 * WEIGHT_R + 0.2, WEIGHT_L + 0.2, WEIGHT_R)
    swept = Pos(mx, w0 + (WEIGHT_L + MOTOR_TOL) / 2, mz) * Rot(90, 0, 0) * Cylinder(WEIGHT_R, WEIGHT_L + MOTOR_TOL)
    module = Pos(*g.module) * rounded_box(*MODULE, 0.6)
    L = g.light
    pipe = Pos(g.led[0], g.led[1], (L["pipe_z0"] + L["pipe_z1"]) / 2) * Cylinder(PIPE_D / 2, L["pipe_z1"] - L["pipe_z0"])
    sleeve = Pos(g.led[0], g.led[1], L["pipe_z0"] + L["sleeve_l"] / 2) * Cylinder(L["sleeve_d"] / 2, L["sleeve_l"])
    sleeve -= Pos(g.led[0], g.led[1], L["pipe_z0"] + L["sleeve_l"] / 2) * Cylinder(PIPE_D / 2, L["sleeve_l"] + 0.1)
    return {
        "xiao": {"xiao": pcb, "xiao_pads": pads, "usb": usb, "soc": shield, "mic": mic, "led": led, "chg_led": chg,
                 "imu": imu, "xiao_joints": under, "usb_tails": tails},
        "batt": batt,
        "button": {"button": sw_body, "button_act": sw_act, "button_stubs": stubs},
        "motor": {"motor": can, "motor_shaft": shaft, "motor_mass": mass},
        "module": {"module": module},
        "light": {"light_pipe": pipe, "light_sleeve": sleeve},
        # check-only envelopes (worst case), not exported for renders
        "_check": {"cell_max_env": env, "motor_swept": swept, "button_rear_web": web},
    }


def vol(a, b) -> float:
    inter = a & b
    return round(sum(s.volume for s in inter.solids()), 4) if inter is not None else 0.0


def check_interference(shell, caseback, cap, window, groups, ribs=None) -> dict:
    """Overlap volume (mm^3) of every real-dimension proxy and worst-case envelope against every printed part and
    every other group. The cell crush ribs are meant to bite a maximum cell: that overlap is reported separately
    (crush_ribs_vs_max_cell) and the envelope is checked against the caseback without the ribs."""
    flat = {f"{gk}.{pk}": s for gk, grp in groups.items() for pk, s in grp.items()}
    out = {"shell": {}, "caseback": {}, "button_cap": {}, "light_window": {}, "part_to_part": {}}
    cb_plain = caseback - ribs if ribs is not None else caseback
    for k, s in flat.items():
        out["shell"][k] = vol(shell, s)
        out["caseback"][k] = vol(cb_plain if k == "_check.cell_max_env" else caseback, s)
        out["button_cap"][k] = vol(cap, s)
        out["light_window"][k] = vol(window, s)
    real = {k: v for k, v in groups.items() if k != "_check"}
    for (ka, ga), (kb, gb) in itertools.combinations(real.items(), 2):
        out["part_to_part"][f"{ka}/{kb}"] = round(sum(vol(a, b) for a in ga.values() for b in gb.values()), 4)
    # worst-case envelopes against everything they must not touch (other groups' real parts)
    for ck, cs in groups["_check"].items():
        own = {"cell_max_env": "batt", "motor_swept": "motor", "button_rear_web": "button"}[ck]
        for gk, grp in real.items():
            if gk != own:
                out["part_to_part"][f"{ck}/{gk}"] = round(sum(vol(cs, b) for b in grp.values()), 4)
    out["cap_to_shell"] = vol(cap, shell)
    out["window_to_shell"] = vol(window, shell)
    out["total"] = round(sum(sum(d.values()) if isinstance(d, dict) else d for d in out.values()), 4)
    out["crush_ribs_vs_max_cell"] = vol(ribs, groups["_check"]["cell_max_env"]) if ribs is not None else 0.0
    return out


def days(mah: float) -> dict:
    """Power budget: days = 0.75 x rated mAh / (mAh/day); bench notes, unpublished."""
    per_day = {"2h_nom": 7.7, "2h_cons": 14.3, "4h_nom": 14.7, "4h_cons": 26.1}
    return {k: round(0.75 * mah / d, 1) for k, d in per_day.items()}


def build(v: Variant, out: Path):
    out.mkdir(parents=True, exist_ok=True)
    g = geometry(v)
    shell = make_shell(g)
    caseback, ribs = make_caseback(g)
    cap = Pos(*g.btn_c) * make_button_cap(g)
    window = Pos(g.led[0], g.led[1], g.ROOF) * make_light_window(g)
    groups = proxies(g)
    clash = check_interference(shell, caseback, cap, window, groups, ribs)
    print("interference total (mm^3):", clash["total"])

    export_step(shell, str(out / "shell.step"))
    export_step(caseback, str(out / "caseback.step"))
    export_step(make_button_cap(g), str(out / "button_cap.step"))
    export_step(make_light_window(g), str(out / "light_window.step"))
    for name, solid in (("shell", shell), ("caseback", caseback), ("button_cap", cap), ("light_window", window)):
        export_stl(solid, str(out / f"{name}.stl"), tolerance=0.005, angular_tolerance=0.08)
    for k in ("thin", "nominal", "thick"):  # print-and-pick flange variants, flange down on the bed (plug up)
        c = Rot(0, -90, 0) * make_button_cap(g, g.cap["variants"][k])
        c = Pos(0, 0, -c.bounding_box().min.Z) * c
        export_stl(c, str(out / f"button_cap_print_{k}.stl"), tolerance=0.005, angular_tolerance=0.08)
    pieces = []
    for gk, grp in groups.items():
        if gk == "_check":
            continue
        for name, solid in grp.items():
            export_stl(solid, str(out / f"proxy_{name}.stl"), tolerance=0.01, angular_tolerance=0.2)
            pieces.append(solid)
    export_step(Compound(label=f"TALIA Band {v.key}", children=[shell, caseback, cap, window, *pieces]),
                str(out / "assembly.step"))

    bb = shell.bounding_box()
    mass = {
        "variant": v.key,
        "cell": asdict(v.cell),
        "envelope_mm": [round(bb.size.X, 2), round(bb.size.Y, 2), round(bb.size.Z, 2)],
        "with_caseback_tunnels_mm": round(g.H + TUN_H + BRIDGE_FLOOR, 2),
        "shell_volume_mm3": round(shell.volume, 1),
        "caseback_volume_mm3": round(caseback.volume, 1),
        "shell_mass_g": {"PA12 (1.01)": round(shell.volume * 1.01e-3, 2), "SLA resin (1.18)": round(shell.volume * 1.18e-3, 2),
                         "PETG (1.27)": round(shell.volume * 1.27e-3, 2), "Al 6061 (2.70)": round(shell.volume * 2.70e-3, 2)},
        "caseback_mass_g_PA12": round(caseback.volume * 1.01e-3, 2),
        "battery_days": days(v.cell.mah),
        "corner_clearance_mm": corner_clearance(g),
        "interference_mm3": clash,
    }
    (out / "mass.json").write_text(json.dumps(mass, indent=2))
    keys = ("W_IN", "L_IN", "W", "L", "H", "ROOF", "R_IN", "Z0", "xiao", "batt", "batt_dims", "cell_max", "cell_bay",
            "col_x", "btn", "btn_dims", "sw", "sw_pocket", "motor_c", "module", "usb_c", "usb_open", "btn_c",
            "btn_open", "cap", "mic", "led", "light", "channel", "lead", "ledges", "stops", "bridge_y", "stack_y",
            "stack_x")
    layout = {k: getattr(g, k) for k in keys}
    layout["motor_detail"] = g.motor
    layout.update(variant=v.key, variant_params=asdict(v), cell=asdict(v.cell), xiao_dims=XIAO, xiao_tall=USB_H,
                  usb=(USB_DEPTH, USB_W), usb_overhang=USB_OH, motor=(MOTOR_D, MOTOR_L), motor_tol=MOTOR_TOL,
                  module_dims=MODULE, wall=v.wall, cb_t=CB_T, seat=SEAT, tape_t=TAPE_T, fdm_hole=FDM_HOLE,
                  fit_clr=FIT_CLR, channel_w=CHANNEL_W, channel_d=CHANNEL_D, strap=(STRAP_W, STRAP_T),
                  tunnel=(TUN_W, TUN_H), envelope=mass["envelope_mm"])
    (out / "layout.json").write_text(json.dumps(layout, indent=2, default=lambda o: None))
    print(json.dumps({k: mass[k] for k in ("envelope_mm", "battery_days", "corner_clearance_mm")}, indent=2))
    return mass


def study() -> list:
    """Length-study options (bench notes, unpublished), from the same rules as geometry()."""
    k = 2 * 0.3 * math.tan(math.radians(TAPER))   # widest section sits on top of the 0.3 mm base chamfer

    def env(w_in, l_in, h):
        return round(w_in + 2.4 - k, 1), round(l_in + 2.4 - k, 1), round(h, 1)

    usb_h = 1.0 + 1.2 + 3.2 + 0.7 + 1.1                       # v3 rule: the XIAO + USB-C stack sets H
    col = 0.3 + 4.75
    a = CELLS["ada1317"]
    rows = [
        ("A", "v3 baseline (as built in CAD)", a, (27.8, 48.9, 7.2)),
        ("B", "Tight ends + R 3.2 corners, same cell", a, env(0.6 + 21 + col, 0.6 + 17.8 + 0.6 + 26.0 + 0.6, usb_h)),
        ("C", "Same cell rotated across the wrist", a, env(0.6 + 26.0 + col, 0.6 + 17.8 + 0.6 + 19.75 + 0.6, usb_h)),
        ("D", "Same cell stacked under the XIAO", a,
         env(0.6 + 21 + col, 0.6 + 26.0 + 0.6, 1.0 + 3.8 + 0.3 + 1.2 + 3.2 + 0.7 + 1.1)),
    ]
    for key, label, vk in (("E", "20 x 20 mm cell + tight ends (v4)", "v4"), ("E'", "v4, 1 mm longer (v4c)", "v4c"),
                           ("F", "16 mm coin cell + tight ends (v4b)", "v4b")):
        g = geometry(VARIANTS[vk])
        rows.append((key, label, VARIANTS[vk].cell, env(g.W_IN, g.L_IN, g.H)))
    p = CELLS["prt13853"]
    rows.append(("G", "110 mAh 15 x 25 mm cell, rotated", p,
                 env(0.6 + p.w + col, 0.6 + 17.8 + 0.6 + p.l + 0.6, max(usb_h, 1.0 + p.t + p.swell + 1.1))))
    return [{"option": k, "what": lab, "cell": c.name, "mah": c.mah, "W": e[0], "L": e[1], "H": e[2],
             "days": days(c.mah)} for k, lab, c, e in rows]


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", default="v4", choices=sorted(VARIANTS))
    ap.add_argument("--study", action="store_true", help="print the geometry of every variant, no export")
    ap.add_argument("--sw-depth", type=float, help="switch body depth incl. actuator (default 4.3, SW016)")
    ap.add_argument("--cell-sink", type=float, help="override the caseback cell pocket depth")
    ap.add_argument("--out", help="output directory (default out_<variant>)")
    a = ap.parse_args()
    if a.study:
        print("| Option | What | Cell | W x L x H (mm) | Days 2 h/day nom / cons | Days 4 h/day nom / cons |")
        print("|---|---|---|---|---|---|")
        for r in study():
            d = r["days"]
            print(f"| {r['option']} | {r['what']} | {r['cell']} | {r['W']} x {r['L']} x {r['H']} | "
                  f"{d['2h_nom']} / {d['2h_cons']} | {d['4h_nom']} / {d['4h_cons']} |")
        for k, v in VARIANTS.items():
            print(k, "corner clearance (mm):", corner_clearance(geometry(v)))
    else:
        v = VARIANTS[a.variant]
        if a.sw_depth is not None:
            v = replace(v, sw_depth=a.sw_depth)
        if a.cell_sink is not None:
            v = replace(v, cell_sink=a.cell_sink)
        default = HERE / ("out_v4" if v.key == "v4" else f"out_{v.key}")
        build(v, Path(a.out) if a.out else default)
