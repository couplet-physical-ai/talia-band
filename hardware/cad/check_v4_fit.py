"""TALIA Band v4: fit of the parts we actually buy against the CAD layout (real dimensions, worst case).

    uv run --with pyyaml python hardware/cad/check_v4_fit.py                    # v4  -> out_v4/fit_real_parts.json
    uv run --with pyyaml python hardware/cad/check_v4_fit.py --variant v4c      # v4c -> out_v4c/fit_real_parts.json
    uv run --with pyyaml python hardware/cad/check_v4_fit.py --dir OLD_OUT --variant v4 --no-write   # any layout

Exit status 1 if any design check FAILs. Every check reads hardware/parts.yaml (Seeed 3D model / OPL KiCad,
TinyCircuits, INEED, SparkFun SW016, StrapHabit) and the variant's layout.json + mass.json from talia_band_v4.py.
The CAD interference matrix in mass.json is computed with the same real-dimension proxies plus worst-case
envelopes (max-accepted cell with swell, motor at +0.3 mm with the weight's swept volume, switch rear features at
the worst-case depth), so a row here and the CAD check fail together.

The checks fall back to the 2026-12-08 layout semantics when a key is missing, so running this script on the
pre-fix out_v4/ reproduces the fit checks' FAILs: the
previously failing conditions are regression-gated in REGRESSION below.
Coordinates: pod frame of talia_band_v4.py (X across the wrist, USB-C at -X; Y along the strap; Z up from the
caseback face). XIAO-local (xl, yl) = from the USB-end PCB edge, from the D0-D6 long edge (the -Y edge in the pod).
"""
import argparse
import json
import math
import sys
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
PARTS = {p["id"]: p for p in yaml.safe_load((HERE.parent / "parts.yaml").read_text())["parts"]}
A, B, C, D = PARTS["A"]["dims"], PARTS["B"], PARTS["C"]["dims"], PARTS["D"]["dims"]
REGRESSION = ["M1d", "M3a", "M4b", "M6a", "M6b", "M7a", "M7c", "M8"]   # design FAILs on 2026-12-08 (+ M2 x3: buy-side)
FDM_HOLE, FIT_CLR = 0.2, 0.15
LEAD_OD, LEAD_BEND_R, KAPTON = 0.5, 1.5, PARTS["K"]["dims"]["t"]
TAIL_H, JOINT_H = 0.5, 0.4


def seg_dist(p, a, b):
    ax, ay = a; bx, by = b; px, py = p
    dx, dy = bx - ax, by - ay
    t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy or 1)))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))


def run(lay, mass, variant):
    rows = []

    def row(key, check, cad, real, margin, status, fix="", physical=""):
        rows.append({"id": key, "check": check, "cad_or_space": cad, "real": real,
                     "margin_mm": None if margin is None else round(margin, 2), "status": status, "fix": fix,
                     "needs_physical_part": physical})

    W_IN, L_IN, ROOF, R_IN, WALL = lay["W_IN"], lay["L_IN"], lay["ROOF"], lay["R_IN"], lay["wall"]
    CB_T = lay["cb_t"]
    X0, Y0, Z0 = lay["xiao"]
    XW, XL, XT = A["pcb"]                                 # the real board, whatever the CAD assumed
    BX, BY, BZ = lay["batt"]
    SWELL = lay["cell"]["swell"]
    cd, lim_all = B["dims"], B["fit_limits"]
    lim = lim_all.get(variant, lim_all) if isinstance(lim_all, dict) else lim_all
    lim = lim if "l_max" in lim else lim_all
    new = "cell_bay" in lay

    # ------------------------------------------------------------ M1 cell bay vs ASR00003 (+3/+2/+0.5 max)
    lmax, wmax, tmax = cd["l"] + cd["tol_l"], cd["w"] + cd["tol_w"], cd["t"] + cd["tol_t"]
    if new:
        cb = lay["cell_bay"]
        bay_l, bay_w, t_room, floor = cb["l"], cb["w"], cb["t_room"], cb["floor"]
        bay_x1 = cb["x0"] + cb["w"]
    else:
        bay_x1 = (BX + lay["batt_dims"][0] + lay["col_x"]) / 2 - 0.25
        bay_w = bay_x1 + W_IN / 2
        bay_l = L_IN / 2 - (BY - lay["stack_y"][3][1] / 2 + 0.25)
        floor, t_room = CB_T, ROOF - CB_T - 0.1
    if bay_l - 0.1 >= lmax:
        st, fx = "PASS", ""
    elif bay_l - 0.1 >= cd["l"] and lim["l_max"] <= bay_l - 0.1 + 1e-6:
        st = "RISK"
        fx = (f"the +{cd['tol_l']} mm length tolerance cannot fit a {lay.get('envelope', [0, lay['L']])[1]:.1f} mm pod "
              f"(needs {lmax + 0.1 - bay_l:.2f} more); incoming inspection: accept L <= {lim['l_max']} (parts.yaml); "
              "short cells: foam shim at the +Y end")
    else:
        st, fx = "FAIL", f"bay {bay_l:.2f} does not hold a nominal cell + 0.1, or the inspection limit exceeds it"
    row("M1a", "Cell bay length (Y) vs ASR00003 L", f"{bay_l:.2f}", f"{cd['l']} (+/-{cd['tol_l']}), max {lmax}",
        bay_l - 0.1 - cd["l"], st, fx, "measure every cell (S2)")
    st = "PASS" if bay_w - wmax >= 0.1 else ("RISK" if bay_w - 0.1 >= cd["w"] else "FAIL")
    row("M1b", "Cell bay width (X) vs ASR00003 W at its maximum", f"{bay_w:.2f}", f"{cd['w']} (+/-{cd['tol_w']}), max {wmax}",
        bay_w - wmax, st, "sized for the max; crush ribs bite a max cell, smaller cells get a foam shim on the +X side"
        if st == "PASS" else f"accept only W <= {bay_w - 0.1:.1f}")
    need_t = tmax + SWELL
    if t_room >= need_t:
        st, fx = "PASS", f"max cell {tmax} + {SWELL} swell fits (cell floor z {floor:.2f})"
    elif t_room - SWELL >= cd["t"]:
        st, fx = "RISK", f"max cell does not fit with swell room: accept T <= {t_room - SWELL:.2f} (parts.yaml {lim['t_max']})"
    else:
        st, fx = "FAIL", "nominal cell + swell does not fit"
    row("M1c", "Cell height vs roof (incl. swell allowance, no tape under the cell)", f"{t_room:.2f} floor to roof",
        f"{cd['t']} (+/-{cd['tol_t']}) + {SWELL} swell", t_room - need_t, st, fx)
    if new:
        ld = lay["lead"]
        r_av = ld["bend_r_avail"]
        r_txt = "straight (exit below the XIAO)" if r_av is None else f"R {r_av:.2f} available"
        m = 99.0 if r_av is None else r_av - LEAD_BEND_R
        row("M1d", "Cell lead exit: bend from the lead end down under the XIAO (to the caseback channel)",
            f"run {ld['run']:.2f}, drop {ld['drop']:.2f} -> {r_txt}", f">= R {LEAD_BEND_R} (3 x OD {LEAD_OD})", m,
            "PASS" if m >= 0 else "FAIL",
            f"lead exits at z {ld['exit_z']:.2f} (cell floor + {lay['cell']['lead_exit_z']} est.), must be <= "
            f"{ld['under_xiao_z_max']:.2f} at the XIAO edge", "lead exit height on a real cell")
    else:
        gap = BY - (Y0 + XL)
        row("M1d", "Cell lead exit: bend room between cell PCM end and XIAO edge", f"{gap:.2f} (with a 0.5 rib in it)",
            f">= {LEAD_BEND_R}", gap - LEAD_BEND_R, "FAIL", "no room to turn the lead down to the BAT pads")
    if "corner_clearance_mm" in mass:
        cc = mass["corner_clearance_mm"]
        m = min(cc.values())
        row("M1e", "Part corners vs the interior plan radius (max cell, XIAO, motor weight, module)",
            f"R_IN {R_IN}", ", ".join(f"{k} {v:+.2f}" for k, v in cc.items()), m, "PASS" if m >= 0 else "FAIL")

    # ------------------------------------------------------------ M2 generic 502020 cells (buy-side, informational)
    for name, (t, w, l) in {"LiPol LP502020 (no PCM)": (5.0, 20.0, 21.0), "DTP502020": (5.2, 20.5, 22.0),
                            "eBay 502020": (5.0, 20.0, 20.0), "DNK 552020": (5.5, 20.0, 20.0)}.items():
        m = min(bay_l - 0.1 - l, bay_w - 0.1 - w, t_room - SWELL - t)
        row("M2", f"Substitute cell {name} {t} x {w} x {l}", f"{bay_l:.2f} L x {bay_w:.2f} W x {t_room:.2f} H",
            f"{l} x {w} x {t}", m, "INFO-FITS" if m >= 0 else "INFO-NO-FIT",
            "buy-side only: the build uses the ASR00003 (B); do not substitute without measuring")

    # ------------------------------------------------------------ M3 motor
    md = lay.get("motor_detail")
    need = D["overall_l"] + D["overall_tol"]
    cad_l, tol = lay["motor"][1], lay.get("motor_tol", 0.0)
    row("M3a", "Motor overall length (can + bearing + weight) in the CAD", f"{cad_l} + {tol} tol",
        f"{D['overall_l']} +/-{D['overall_tol']}", cad_l + tol - need, "PASS" if cad_l + tol >= need - 1e-6 else "FAIL",
        "" if cad_l + tol >= need else "proxy is too short")
    r_w = D["weight_r"]
    if md:
        sw_y1 = lay["btn"][1] + lay["btn_dims"][1] + 0.15
        room = md["can_rear_y"] - sw_y1
        row("M3b", "Motor rear lead bend (can rear to the switch end, column)", f"{room:.2f}", f">= {LEAD_BEND_R}",
            room - LEAD_BEND_R, "PASS" if room >= LEAD_BEND_R else "FAIL", "motor at the +Y end, switch beside the XIAO")
        row("M3e", "Weight (worst case +0.3) vs the +X+Y corner arc", f"{md['arc_y']:.2f} arc",
            f"weight end {md['weight_end_max_y']:.2f}", md["arc_y"] - md["weight_end_max_y"] - 0.2,
            "PASS" if md["arc_y"] - md["weight_end_max_y"] >= 0.2 - 1e-6 else "FAIL", "0.2 spin clearance")
        axis = md["axis_z"]
    else:
        btn_y1 = lay["btn"][1] + lay["btn_dims"][1]
        mx = lay["motor_c"][0]; x_edge = mx + r_w
        y_arc = L_IN / 2 - R_IN + math.sqrt(max(0.0, R_IN ** 2 - (x_edge - (W_IN / 2 - R_IN)) ** 2)) \
            if x_edge > W_IN / 2 - R_IN else L_IN / 2
        room = y_arc - 0.2 - btn_y1
        row("M3b", "Motor + rear lead bend in the column", f"{room:.2f}", f"{need:.1f} + 1.5",
            room - need - 1.5, "RISK" if room - need >= 1.0 else "FAIL")
        axis = lay["motor_c"][2]
    spin = axis - r_w - CB_T
    row("M3c", "Eccentric weight clearance to the caseback", f"axis z {axis:.2f}", f"R {r_w}", spin,
        "PASS" if spin >= 0.3 - 1e-6 else "RISK", "saddle cradle raises the axis; keep RTV off the weight")
    can_x0 = lay["motor_c"][0] - D["can_d"] / 2
    cell_x1 = BX + (lay["cell_max"][0] if new else lay["batt_dims"][0])
    wall_gap = W_IN / 2 - (lay["motor_c"][0] + D["can_d"] / 2)
    m = min(can_x0 - cell_x1 - 0.1, wall_gap - 0.05)
    row("M3d", "Motor can between the (max) cell and the +X wall", f"{can_x0 - cell_x1:.2f} to cell, {wall_gap:.2f} to wall",
        f"Ø{D['can_d']}", m, "PASS" if m >= 0 else "FAIL")

    # ------------------------------------------------------------ M4 switch
    sw = lay.get("sw")
    if sw:
        cap = lay["cap"]
        fl_min = cap["variants"]["thin"]
        ok = sw["depth"] >= C["depth"] and fl_min >= 0.4 - 1e-6
        row("M4a", "Switch body depth (4.3 +/-0.1) + cap flange variants in the column",
            f"tip x {sw['tip_x']:.2f}, flange {cap['flange_t']:.2f} (thin {fl_min:.2f} / thick {cap['variants']['thick']:.2f})",
            f"{C['depth']} +/-0.1 body; rear features to {sw['leg_depth']} below the body floor (SW016)",
            fl_min - 0.4, "PASS" if ok else "FAIL",
            "worst-case rear legs/pegs sit in the caseback pocket under the lifted XIAO; a body deeper than 4.4 mm "
            "needs a wider pod (talia_band_v4.py --sw-depth)", "COM-10791 depth and where the rear pegs sit")
        px0, px1, py0, py1, pfl = lay["sw_pocket"]
        room = sw["floor_z"] - pfl
        cover = min(sw["rear_x"] - sw["stub_d"] / 2 - px0, px1 - (sw["sig_x"] + sw["stub_d"] / 2),
                    (sw["y"] - 3.5 - sw["stub_d"] / 2) - py0, py1 - (sw["y"] + 3.5 + sw["stub_d"] / 2))
        m = min(room - (C_STUB := sw["stub"]) - 0.2, cover)
        row("M4b", "Switch leg stubs (4 x 0.8 + heat-shrink) in the caseback pocket", f"{room:.2f} deep under the body, "
            f"pocket x {px0:.2f}-{px1:.2f}", f"stub {C_STUB} + 0.2 joint, legs at pitch 5.0 / 7.0", m,
            "PASS" if m >= 0 else "FAIL")
        back_gap = sw["back_x"] - (X0 + XW)
        stops = lay.get("stops", [])
        st = "PASS" if back_gap <= 0.15 + 1e-6 and stops else "RISK"
        row("M4c", "Switch reaction (~2 N): back face on the XIAO end edge, XIAO on -X stops",
            f"{back_gap:.2f} gap (Kapton {KAPTON})", f"{len(stops)} stop posts", 0.15 - back_gap, st,
            "Kapton on the PCB end edge; load path switch -> PCB -> stops -> wall")
        row("M4d", "Actuator travel vs cap pre-gap", f"pre-gap {cap['pregap']}, flange thin/nominal/thick",
            "travel not stated (typ 0.25)", None, "RISK", "print the three caps (button_cap_print_thin/_nominal/_thick.stl), keep the "
            "one with a crisp click and no pre-press", "actuator travel and cap feel")
    else:
        col_depth = W_IN / 2 - 0.4 - 0.05 - lay["col_x"]
        row("M4a", "Switch depth incl. actuator vs column", f"{col_depth:.2f}", f"{C['depth']} / ~6.75",
            col_depth - C["depth"], "RISK")
        row("M4b", "Switch legs vs space under the switch", "0.0", "stubs >= 0.8 + wire", -0.8, "FAIL")
        row("M4c", "Switch backing", f"{lay['col_x'] - (X0 + XW):.2f} gap", "", None, "RISK")
        row("M4d", "Actuator travel vs cap pre-gap", "0.05", "", None, "RISK")

    # ------------------------------------------------------------ M5 driver module
    if "module" in lay:
        mxc, myc, _ = lay["module"]
        mdim = lay["module_dims"]
        y_room = (lay["btn"][1] - 0.15) - (-L_IN / 2)
        x_room = W_IN / 2 - lay["col_x"]
        m = min(y_room - mdim[1], x_room - mdim[0])
        row("M5", "Driver module (10 x 4 x 3 heat-shrunk) beside the XIAO, -Y end of the column",
            f"{y_room:.2f} L x {x_room:.2f} W", f"{mdim[1]} x {mdim[0]} x {mdim[2]} (est.)", m, "PASS" if m >= 0 else "FAIL")

    # ------------------------------------------------------------ M6 under / around the XIAO
    under = Z0 - CB_T
    ch = lay.get("channel", [])
    if ch:
        ch_floor = CB_T - lay["channel_d"]
        pads = [(X0 + A["bat_plus_xy"][0], Y0 + A["bat_plus_xy"][1]), (X0 + A["bat_minus_xy"][0], Y0 + A["bat_minus_xy"][1])]
        d_pad = max(min(seg_dist(p, a, b) for a, b in zip(ch, ch[1:])) for p in pads)
        cover = lay["channel_w"] / 2 - d_pad - A["bat_pad"][1] / 2
        space = Z0 - ch_floor
        m = min(space - (JOINT_H + LEAD_OD), cover + 0.2)
        row("M6a", "Space under the BAT pads for the lap joints + leads (lift + channel)", f"{space:.2f}",
            f">= {JOINT_H + LEAD_OD} ({JOINT_H} joint + {LEAD_OD} wire); pads inside the 2.4 channel", m,
            "PASS" if m >= 0 else "FAIL", f"pad centre {d_pad:.2f} from the channel axis")
    else:
        row("M6a", "Space under the XIAO for the BAT-pad joints and leads", f"{under:.2f}", ">= 0.9", under - 0.9, "FAIL")
    row("M6b", "USB-C shell-leg solder tails under the XIAO", f"{under:.2f}", f"{TAIL_H} (0.3-0.5 est.)", under - TAIL_H - 0.05,
        "PASS" if under - TAIL_H >= 0.05 else "FAIL", "", "XIAO underside tail height")
    eg = Y0 + L_IN / 2
    lg = (lay["cell_bay"]["y0"] if new else BY) - (Y0 + XL)
    m = min(eg, lg) - 0.3 - 0.1
    row("M6c", "Castellation fillets (<= 0.3) vs end wall and cell", f"{eg:.2f} end gap, {lg:.2f} lead gap",
        "top-side lap joint, <= 0.3 fillet", m, "PASS" if m >= -1e-6 else "RISK")
    if ch:
        run_len = sum(math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in zip(ch, ch[1:])) + 1.5
        row("M6d", "Cell lead length to the BAT pads (channel route + drop)", f"{run_len:.1f} route",
            f"{cd['lead_len']} +/-{cd['lead_tol']} (TinyCircuits page: 12)", cd["lead_len"] - cd["lead_tol"] - run_len, "RISK",
            "a short lead needs the Kynar extension (J); the splice (heat-shrunk, <= 1.0 OD) fits the 1.1 mm channel",
            "cell lead length")

    # ------------------------------------------------------------ M7 light pipe vs LED
    led_cad = (lay["led"][0] - X0, lay["led"][1] - Y0)
    led_real = tuple(A["user_led_xy"])
    off = math.hypot(led_cad[0] - led_real[0], led_cad[1] - led_real[1])
    row("M7a", "REC window / pipe centre vs XIAO user LED", f"({led_cad[0]:.2f}, {led_cad[1]:.2f})", f"{led_real}",
        0.1 - off, "PASS" if off <= 0.1 else "FAIL", f"{off:.2f} mm off")
    lt = lay.get("light")
    if lt:
        usb_y1 = A["pcb"][1] / 2 + A["usb_c"]["w"] / 2
        sl = (led_real[1] - lt["sleeve_d"] / 2) - usb_y1
        row("M7b", "Red CHG LED light: black sleeve on the pipe, clear of USB-C", f"sleeve Ø{lt['sleeve_d']} x {lt['sleeve_l']}",
            f"USB-C edge yl {usb_y1:.2f}", sl, "RISK" if sl >= 0 else "FAIL",
            "sleeve fits (geometry PASS); whether the REC window still glows while charging needs a lit board",
            "light leakage CHG -> REC window")
        seat = lt["socket_d"] - lt["pipe_d"] - 0.1 if lt.get("socket_depth") else lt["flange_d"] - lt["pipe_d"] - 0.6
        m = min(seat, lt["hole_d"] - lt["window_d"] - FDM_HOLE + 1e-9)
        row("M7c", "Ø1.5 pipe butted under the window flange; Ø1.6 window plug in the printed hole",
            f"flange Ø{lt['flange_d']}, hole Ø{lt['hole_d']}", f"pipe Ø{lt['pipe_d']}, plug Ø{lt['window_d']}", m,
            "PASS" if m >= -1e-6 else "FAIL", f"pipe cut to {lt['pipe_l']} mm; RTV dot centres it")
    else:
        row("M7b", "Red charge LED next to the REC pipe", "", "", None, "RISK")
        row("M7c", "1.5 mm pipe vs REC slot", "slot 1.0 x 2.4", "pipe 1.5", -0.5, "FAIL")

    # ------------------------------------------------------------ M8 mic
    mic_cad = (lay["mic"][0] - X0, lay["mic"][1] - Y0)
    mic_real = tuple(A["mic_port_xy"])
    offm = math.hypot(mic_cad[0] - mic_real[0], mic_cad[1] - mic_real[1])
    row("M8", "3-slot grille centre vs mic port (top-ported, Ø0.325)", f"({mic_cad[0]:.2f}, {mic_cad[1]:.2f})",
        f"{mic_real}", 0.3 - offm, "PASS" if offm <= 0.3 else "FAIL", f"{offm:.2f} mm off", "acoustic path through mesh")

    # ------------------------------------------------------------ M9 USB-C
    usb_w, usb_h, oh = A["usb_c"]["w"], A["usb_c"]["h_above_pcb"], A["usb_c"]["overhang"]
    z_bot, z_top = Z0 + XT, Z0 + XT + usb_h
    ow, ohh = lay.get("usb_open", (9.2, 3.6))
    oz0, oz1 = lay["usb_c"][2] - ohh / 2, lay["usb_c"][2] + ohh / 2
    need = FIT_CLR + FDM_HOLE / 2
    m = (ow - usb_w) / 2 - need
    row("M9a", "USB-C opening width vs receptacle (+0.15 clearance +0.2 FDM)", f"{ow}", f"{usb_w}", m,
        "PASS" if m >= -1e-6 else "RISK")
    m = min(z_bot - oz0, oz1 - z_top) - need
    row("M9b", "USB-C opening height vs receptacle", f"z {oz0:.2f}-{oz1:.2f}", f"z {z_bot:.2f}-{z_top:.2f}", m,
        "PASS" if m >= -1e-6 else "RISK")
    face = -W_IN / 2 - WALL
    rec_face = X0 - oh
    row("M9c", "Receptacle face vs outer surface (plug engagement)", f"outer {face:.2f}", f"face {rec_face:.2f}",
        rec_face - face, "PASS" if rec_face - face >= 0 else "FAIL")
    row("M9d", "Receptacle overhang vs side gap + wall", f"{(X0 + W_IN / 2) + WALL:.2f}", f"{oh}",
        (X0 + W_IN / 2) + WALL - oh, "PASS" if (X0 + W_IN / 2) + WALL - oh >= 0 else "FAIL")

    # ------------------------------------------------------------ M10 strap, M11 stack, M12 cap
    tw, th = lay["tunnel"]
    sd = PARTS["Z"]["dims"]
    row("M10", "Strap through the caseback tunnels", f"{tw} x {th}", f"{sd['w']} x {sd['t']}",
        min(tw - sd["w"], th - sd["t"]), "PASS")
    row("M11a", "USB-C top vs roof", f"roof {ROOF:.2f}", f"{z_top:.2f}", ROOF - z_top, "PASS" if ROOF - z_top >= 0.2 else "RISK")
    tape = lay.get("tape_t")
    row("M11b", "Caseback adhesive (9474LE) vs seat depth", f"seat {CB_T} + {tape or 0}", f"{PARTS['S']['dims']['t']} tape",
        None if tape is None else tape - PARTS["S"]["dims"]["t"], "PASS" if tape and tape >= PARTS["S"]["dims"]["t"] else "RISK",
        "seat deepened by the tape thickness: caseback flush", "9474LE adhesion to PLA/PETG")
    if "btn_open" in lay:
        pw, ph = lay["btn_open"]
        plug, fl = lay["cap"]["plug"], lay["cap"]["flange"]
        m = min((pw - plug[0]) / 2 - need, (ph - plug[1]) / 2 - need, (fl[0] - pw) / 2 - 0.2, (fl[1] - ph) / 2 - 0.1)
        row("M12", "Button cap plug in the wall hole (+FDM), flange overlap", f"hole {pw} x {ph}",
            f"plug {plug[0]} x {plug[1]}, flange {fl[0]} x {fl[1]}", m, "PASS" if m >= -1e-6 else "FAIL")

    # ------------------------------------------------------------ CAD interference with the real proxies
    clash = mass.get("interference_mm3", {})
    tot = clash.get("total")
    has_env = "_check.cell_max_env" in clash.get("shell", {})
    row("CAD", "B-rep interference: printed parts x real-dimension proxies x worst-case envelopes",
        "mass.json", "real proxies" + (" + envelopes" if has_env else " (old stand-in proxies)"), None if tot is None else -tot,
        "PASS" if tot == 0 and has_env else ("FAIL" if tot else "RISK"),
        f"crush ribs vs max cell {clash.get('crush_ribs_vs_max_cell', 0)} mm^3 (intended)" if has_env else
        "stand-in proxies: 0 mm^3 does not prove the real parts fit")
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", default="v4")
    ap.add_argument("--dir", help="CAD output folder (default out_<variant>)")
    ap.add_argument("--no-write", action="store_true")
    a = ap.parse_args()
    d = Path(a.dir) if a.dir else HERE / ("out_v4" if a.variant == "v4" else f"out_{a.variant}")
    lay = json.loads((d / "layout.json").read_text())
    mass = json.loads((d / "mass.json").read_text()) if (d / "mass.json").exists() else {}
    rows = run(lay, mass, a.variant)
    if not a.no_write:
        (d / "fit_real_parts.json").write_text(json.dumps(rows, indent=2))
    print(f"### {a.variant}: {d}\n")
    print("| ID | Check | CAD / space | Real part | Margin (mm) | Status | Note |")
    print("|---|---|---|---|---|---|---|")
    for r in rows:
        m = "" if r["margin_mm"] is None else f"{r['margin_mm']:+.2f}"
        print(f"| {r['id']} | {r['check']} | {r['cad_or_space']} | {r['real']} | {m} | **{r['status']}** | {r['fix']} |")
    n = {s: sum(r["status"] == s for r in rows) for s in ("PASS", "RISK", "FAIL", "INFO-FITS", "INFO-NO-FIT")}
    print(f"\n{n}")
    reg = {r["id"]: r["status"] for r in rows if r["id"] in REGRESSION}
    bad = [k for k in REGRESSION if reg.get(k) != "PASS"]
    print("regression (2026-12-08 FAILs must PASS):", "ok" if not bad else f"still failing {bad}")
    phys = sorted({r["needs_physical_part"] for r in rows if r["needs_physical_part"]})
    print("needs a physical part:", "; ".join(phys))
    sys.exit(1 if n["FAIL"] or bad else 0)


if __name__ == "__main__":
    main()
