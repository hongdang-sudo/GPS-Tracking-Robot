from flask import Flask, jsonify, render_template, request
import math
import os
import struct
import time
import urllib.parse
import urllib.request

import requests

app = Flask(__name__)

DEFAULT_FIREBASE_DB_URL = os.environ.get(
    "FIREBASE_DB_URL",
    "https://fir-143ab-default-rtdb.firebaseio.com",
).rstrip("/")
DEFAULT_ROBOT_ID = os.environ.get("ROBOT_ID", "robot01")

# Optional server-side defaults. The browser can override these.
app.config["FIREBASE_DB_URL"] = DEFAULT_FIREBASE_DB_URL
app.config["ROBOT_ID"] = DEFAULT_ROBOT_ID


def clean_db_url(db_url: str) -> str:
    db_url = (db_url or DEFAULT_FIREBASE_DB_URL).strip().rstrip("/")
    if not db_url.startswith("https://"):
        raise ValueError("Firebase DB URL must start with https://")
    return db_url


def clean_robot_id(robot_id: str) -> str:
    robot_id = (robot_id or DEFAULT_ROBOT_ID).strip()
    if not robot_id:
        raise ValueError("Missing robot_id")
    # Keep path safe for Firebase REST URL.
    for bad in ["/", "#", "$", "[", "]", "."]:
        if bad in robot_id:
            raise ValueError("robot_id contains invalid character")
    return robot_id


def firebase_url(db_url: str, path: str) -> str:
    db_url = clean_db_url(db_url)
    path = path.strip("/")
    return f"{db_url}/{path}.json"


def firebase_put(db_url: str, path: str, data: dict, timeout: int = 8):
    url = firebase_url(db_url, path)
    resp = requests.put(url, json=data, timeout=timeout)
    if resp.status_code >= 300:
        raise RuntimeError(f"Firebase PUT failed {resp.status_code}: {resp.text}")
    return resp.json()


def firebase_get(db_url: str, path: str, timeout: int = 8):
    url = firebase_url(db_url, path)
    resp = requests.get(url, timeout=timeout)
    if resp.status_code >= 300:
        raise RuntimeError(f"Firebase GET failed {resp.status_code}: {resp.text}")
    return resp.json()


def compute_heading(lat1, lng1, lat2, lng2):
    d_lng = math.radians(lng2 - lng1)
    rlat1 = math.radians(lat1)
    rlat2 = math.radians(lat2)
    x = math.sin(d_lng) * math.cos(rlat2)
    y = math.cos(rlat1) * math.sin(rlat2) - math.sin(rlat1) * math.cos(rlat2) * math.cos(d_lng)
    return (math.degrees(math.atan2(x, y)) + 360.0) % 360.0


def compute_distance_m(lat1, lng1, lat2, lng2):
    r = 6371000.0
    d_lat = math.radians(lat2 - lat1)
    d_lng = math.radians(lng2 - lng1)
    a = (
        math.sin(d_lat / 2) ** 2
        + math.cos(math.radians(lat1))
        * math.cos(math.radians(lat2))
        * math.sin(d_lng / 2) ** 2
    )
    return r * 2.0 * math.atan2(math.sqrt(a), math.sqrt(1.0 - a))


def normalize_points(points):
    norm = []
    for pt in points or []:
        lat = float(pt["lat"])
        lng = float(pt.get("lng", pt.get("lon")))
        if not (-90.0 <= lat <= 90.0):
            raise ValueError(f"Invalid latitude: {lat}")
        if not (-180.0 <= lng <= 180.0):
            raise ValueError(f"Invalid longitude: {lng}")
        norm.append({"lat": lat, "lng": lng})
    return norm


def build_waypoint_packet(points):
    """
    Protocol v2, compatible with earlier STM32 receiver:
      AA 55
      N: uint16 big-endian
      point[i]: lat(float32 LE), lng(float32 LE), heading(float32 LE), dist(uint16 LE)
      checksum: XOR from N high byte through last point byte
      FF FE
    Total bytes = 7 + N * 14
    """
    pts = normalize_points(points)
    n = len(pts)

    if n <= 0:
        raise ValueError("No waypoint to send")
    if n > 1200:
        raise ValueError("Too many waypoints; increase point spacing")

    packet = bytearray([0xAA, 0x55])
    packet += bytes([(n >> 8) & 0xFF, n & 0xFF])

    for i, pt in enumerate(pts):
        lat = pt["lat"]
        lng = pt["lng"]

        if i < n - 1:
            nxt = pts[i + 1]
            heading = compute_heading(lat, lng, nxt["lat"], nxt["lng"])
            dist_m = compute_distance_m(lat, lng, nxt["lat"], nxt["lng"])
        elif n > 1:
            prv = pts[i - 1]
            heading = compute_heading(prv["lat"], prv["lng"], lat, lng)
            dist_m = 0.0
        else:
            heading = 0.0
            dist_m = 0.0

        dist_u16 = min(int(round(dist_m)), 65535)
        packet += struct.pack("<f", lat)
        packet += struct.pack("<f", lng)
        packet += struct.pack("<f", heading)
        packet += struct.pack("<H", dist_u16)

    chk = 0
    for b in packet[2:]:
        chk ^= b
    packet += bytes([chk, 0xFF, 0xFE])
    return packet, n


def send_waypoints_to_firebase(points, db_url: str, robot_id: str):
    db_url = clean_db_url(db_url)
    robot_id = clean_robot_id(robot_id)
    packet, n = build_waypoint_packet(points)
    seq = int(time.time() * 1000)
    cmd = {
        "seq": seq,
        "protocol": "AA55-v2-float32",
        "packet_hex": packet.hex().upper(),
        "point_count": n,
        "byte_count": len(packet),
        "created_at": int(time.time()),
        "source": "flask-web",
    }
    firebase_put(db_url, f"robots/{robot_id}/command", cmd)
    firebase_put(
        db_url,
        f"robots/{robot_id}/status/web_last_send",
        {
            "ok": True,
            "seq": seq,
            "point_count": n,
            "byte_count": len(packet),
            "time": int(time.time()),
        },
    )
    return True, f"Sent {n} points to Firebase ({len(packet)} bytes), seq={seq}"


@app.route("/")
def index():
    return render_template(
        "index.html",
        default_db_url=DEFAULT_FIREBASE_DB_URL,
        default_robot_id=DEFAULT_ROBOT_ID,
    )


@app.route("/api/ping")
def ping():
    return jsonify({"ok": True, "app": "firebase-waypoint-car-nav"})


@app.route("/api/firebase_ping", methods=["POST"])
def firebase_ping():
    data = request.get_json(silent=True) or {}
    db_url = data.get("db_url", DEFAULT_FIREBASE_DB_URL)
    robot_id = data.get("robot_id", DEFAULT_ROBOT_ID)
    try:
        db_url = clean_db_url(db_url)
        robot_id = clean_robot_id(robot_id)
        payload = {"ok": True, "source": "flask-web", "time": int(time.time())}
        firebase_put(db_url, f"robots/{robot_id}/web_ping", payload)
        return jsonify({"success": True, "message": "Firebase OK", "data": payload})
    except Exception as e:
        return jsonify({"success": False, "message": str(e)}), 500


@app.route("/api/send", methods=["POST"])
def send_waypoints():
    data = request.get_json(silent=True) or {}
    points = data.get("road_coords") or data.get("waypoints") or []
    db_url = data.get("db_url", DEFAULT_FIREBASE_DB_URL)
    robot_id = data.get("robot_id", DEFAULT_ROBOT_ID)

    try:
        ok, msg = send_waypoints_to_firebase(points, db_url, robot_id)
        return jsonify({"success": ok, "message": msg})
    except Exception as e:
        return jsonify({"success": False, "message": str(e)}), 500


@app.route("/api/current")
def api_current():
    db_url = request.args.get("db_url", DEFAULT_FIREBASE_DB_URL)
    robot_id = request.args.get("robot_id", DEFAULT_ROBOT_ID)
    try:
        db_url = clean_db_url(db_url)
        robot_id = clean_robot_id(robot_id)
        data = firebase_get(db_url, f"robots/{robot_id}/current")
        return jsonify({"success": True, "data": data})
    except Exception as e:
        return jsonify({"success": False, "message": str(e)}), 500


@app.route("/api/robot_status")
def api_robot_status():
    db_url = request.args.get("db_url", DEFAULT_FIREBASE_DB_URL)
    robot_id = request.args.get("robot_id", DEFAULT_ROBOT_ID)
    try:
        db_url = clean_db_url(db_url)
        robot_id = clean_robot_id(robot_id)
        data = firebase_get(db_url, f"robots/{robot_id}/status")
        return jsonify({"success": True, "data": data})
    except Exception as e:
        return jsonify({"success": False, "message": str(e)}), 500


@app.route("/api/route")
def proxy_route():
    coords = request.args.get("coords", "").strip()
    if not coords:
        return jsonify({"code": "Error", "message": "Missing coords"}), 400

    try:
        encoded_coords = urllib.parse.quote(coords, safe=";,")
        url = (
            f"https://router.project-osrm.org/route/v1/driving/{encoded_coords}"
            "?overview=full&geometries=geojson&steps=false&continue_straight=true"
        )
        req = urllib.request.Request(url, headers={"User-Agent": "Firebase-Waypoint-Navigator/3.0"})
        with urllib.request.urlopen(req, timeout=18) as resp:
            body = resp.read().decode("utf-8")
        return app.response_class(body, mimetype="application/json")
    except Exception as e:
        return jsonify({"code": "Error", "message": str(e)}), 500


@app.route("/api/build_preview", methods=["POST"])
def build_preview():
    data = request.get_json(silent=True) or {}
    points = data.get("road_coords") or data.get("waypoints") or []
    try:
        packet, n = build_waypoint_packet(points)
        return jsonify(
            {
                "success": True,
                "point_count": n,
                "byte_count": len(packet),
                "packet_hex_prefix": packet.hex().upper()[:160],
            }
        )
    except Exception as e:
        return jsonify({"success": False, "message": str(e)}), 400


if __name__ == "__main__":
    print("Firebase Waypoint Navigator starting...")
    print(f"Default Firebase DB: {DEFAULT_FIREBASE_DB_URL}")
    print(f"Default Robot ID: {DEFAULT_ROBOT_ID}")
    print("Open http://127.0.0.1:5000")
    app.run(host="127.0.0.1", port=5000, debug=True)
