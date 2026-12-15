#!/usr/bin/env python3
"""
おせっかいさん Mac側サーバー + ミニアプリ（APIなし版）
  M5(録音) -> /audio に POST -> Whisperで文字起こし(Mac上・無料) -> 返事を保存
  -> M5にひとこと返す / Macのミニアプリ「音声相談」ページに履歴を出す

準備:
  python3 -m venv venv && source venv/bin/activate
  pip install flask faster-whisper numpy
  python3 osekkai_server.py

Macで http://localhost:5055/voice を開くと、音声相談の履歴が見られます。
データは、このファイルと同じ場所の data フォルダ(記録 records.json と録音 wav)に保存されます。
サーバーを止めたあとは、data/history.html をダブルクリックすると、履歴と録音を見られます。
"""
import html
import json
import os
import random
import re
import subprocess
import threading
import time
import urllib.request
import wave
from datetime import datetime

import numpy as np
from faster_whisper import WhisperModel
from flask import Flask, Response, abort, redirect, request, send_file

# ================= 設定 =================
PORT = 5055                                   # 5000番はMacのAirPlayと重なるので使わない
WHISPER_MODEL = os.environ.get("WHISPER_MODEL", "small")   # tiny/base/small/medium（大きいほど正確で遅い）
SPEAK = True                                  # Mac が返事を声で読む(macOSの say コマンド)
SAY_VOICE = "Kyoko"                           # 日本語の声
# Lovableのアプリに記録を送る設定(使わないなら空のままでOK)。ターミナルで次のように設定します:
#   export OSEKKAI_PUSH_URL="https://....(Lovableが作った受け取り口のURL)"
#   export OSEKKAI_PUSH_TOKEN="(受け取り口の合言葉)"
PUSH_URL = os.environ.get("OSEKKAI_PUSH_URL", "")
PUSH_TOKEN = os.environ.get("OSEKKAI_PUSH_TOKEN", "")
SITE = "https://osekkai-care-compass.lovable.app"          # 既存のおせっかいさんのサイト(メニューのリンク先)

HOTLINE = "よりそいホットライン 0120-279-338(24時間・無料)。いま危険なときは 110 か 119 に電話してね。"

W_CONSULT = ["相談", "そうだん", "悩み", "なやみ", "困って", "こまって", "つらい", "辛い",
             "不安", "心配", "眠れ", "しんどい", "話を聞いて", "聞いてほしい", "助けて", "たすけて"]
W_DANGER = ["死にたい", "しにたい", "消えたい", "きえたい", "自殺", "じさつ", "自傷", "リスカ",
            "いなくなりたい", "生きていたくない", "傷つけたい", "死のう"]

# 話の内容のタグ（ここに言葉を足すと、タグが増えます）
TOPICS = [
    ("くらし・お金", ["お金", "家賃", "給料", "借金", "生活", "仕事", "会社", "バイト", "学費", "ごはん"]),
    ("こころ", ["不安", "つらい", "辛い", "しんどい", "さみしい", "寂しい", "悲しい", "イライラ", "落ち込"]),
    ("睡眠", ["眠れ", "寝れ", "寝られ", "不眠", "夜更かし"]),
    ("介護・高齢", ["介護", "物忘れ", "認知", "祖母", "祖父", "おばあ", "おじい", "施設", "母が", "父が"]),
    ("学校・人間関係", ["学校", "友達", "友だち", "いじめ", "先生", "クラス", "職場", "上司"]),
]

# 返事（ここを書き換えると、好きなセリフにできます）
#   short = M5の画面に出すひとこと(30文字以内がおすすめ) / long = ミニアプリとMacに出す返事
REPLIES = {
    "chat": [
        ("お話ししてくれてありがとう", "話しかけてくれてありがとう。今日はどんな一日だった？"),
        ("今日はどんな日だった？", "こんにちは。よかったら、今日あったことを聞かせてね。"),
    ],
    "consult": [
        ("話してくれてありがとう", "話してくれてありがとう。つらい気持ちをここまで話せたのは、えらいよ。もう少し詳しく聞かせてくれる？"),
        ("ゆっくり聞かせてね", "ゆっくりで大丈夫。いちばん気になっていることは、どんなこと？"),
    ],
    "danger": [
        ("ひとりで抱えないでね", "打ち明けてくれてありがとう。ひとりで抱えなくていいよ。" + HOTLINE),
    ],
}
HALLUCINATIONS = ["ご視聴ありがとうございました", "ご視聴ありがとうございます", "チャンネル登録",
                  "おやすみなさい", "ありがとうございました"]

KIND_CODE = {"chat": 1, "consult": 2, "danger": 3}
KIND_LABEL = {"chat": "雑談", "consult": "相談", "danger": "あぶない言葉"}

# ================= 保存 =================
BASE = os.path.dirname(os.path.abspath(__file__))
DATA_DIR = os.path.join(BASE, "data")
WAV_DIR = os.path.join(DATA_DIR, "wav")
DB_PATH = os.path.join(DATA_DIR, "records.json")
os.makedirs(WAV_DIR, exist_ok=True)

db_lock = threading.Lock()
LAST_M5 = [0.0]                                       # M5から最後に連絡があった時刻
try:
    with open(DB_PATH, encoding="utf-8") as f:
        RECORDS = json.load(f)
except (FileNotFoundError, json.JSONDecodeError):
    RECORDS = []


def save_db():
    tmp = DB_PATH + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(RECORDS, f, ensure_ascii=False, indent=1)
    os.replace(tmp, DB_PATH)


def find(rid):
    if not re.fullmatch(r"[0-9_]+", rid or ""):
        return None
    return next((r for r in RECORDS if r["id"] == rid), None)


def wav_path(rid):
    return os.path.join(WAV_DIR, rid + ".wav")


def save_wav(pcm, rate, rid):
    with wave.open(wav_path(rid), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)


# ================= 音声認識・分類 =================
print(f"Whisper({WHISPER_MODEL})を読み込み中... 初回はダウンロードに時間がかかります")
whisper = WhisperModel(WHISPER_MODEL, device="cpu", compute_type="int8")
whisper_lock = threading.Lock()


def transcribe(pcm):
    audio = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
    if audio.size < 8000:
        return ""
    peak = float(np.abs(audio).max())
    if peak > 0:
        audio = audio * min(0.9 / peak, 30.0)
    with whisper_lock:
        segments, _ = whisper.transcribe(audio, language="ja", beam_size=5, vad_filter=True)
        text = "".join(s.text for s in segments).strip()
    if len(text) < 2 or (len(text) < 20 and any(h in text for h in HALLUCINATIONS)):
        return ""
    return text


def classify(text):
    if any(w in text for w in W_DANGER):
        return "danger"
    if any(w in text for w in W_CONSULT):
        return "consult"
    return "chat"


def topics_of(text):
    return [name for name, words in TOPICS if any(w in text for w in words)]


def one_line(s):
    return " ".join(s.replace("\r", " ").replace("\n", " ").split())


# ================= 表示の部品 =================
WEEK = "月火水木金土日"


def fmt_time(ts):
    d = datetime.fromtimestamp(ts)
    return f"{d.month}月{d.day}日({WEEK[d.weekday()]}) {d:%H:%M}"


def fmt_dur(sec):
    s = int(round(sec))
    return f"{s // 60}:{s % 60:02d}"


def title_of(r):
    t = r["heard"]
    return t if len(t) <= 22 else t[:22] + "…"


def esc(s):
    return html.escape(s, quote=True)


CSS = """
*{box-sizing:border-box}
body{margin:0;font-family:-apple-system,'Hiragino Sans',sans-serif;background:#eef5f9;color:#233;line-height:1.6}
header{background:#fff;padding:12px 16px;border-bottom:1px solid #d6e4ec;position:sticky;top:0;z-index:5}
header a{color:#2585c4;font-weight:700;font-size:18px;text-decoration:none}
main{max-width:640px;margin:0 auto;padding:16px 16px 96px}
h1{font-size:22px;margin:8px 0 4px}
.sub{color:#678;margin:0 0 16px;font-size:14px}
.card{display:block;background:#fff;border-radius:14px;padding:12px 16px;margin:10px 0;border-left:6px solid #a5cbdc;color:inherit;text-decoration:none;box-shadow:0 1px 3px rgba(40,80,100,.08)}
.card.consult{border-color:#f0a8c4}.card.danger{border-color:#ee6352}
.card b{font-size:16px}.meta{color:#789;font-size:12px;margin-top:2px}
.chip{display:inline-block;font-size:11px;padding:1px 9px;border-radius:99px;background:#e1eef5;color:#356;margin:6px 4px 0 0}
.chip.new{background:#ee6352;color:#fff}.chip.done{background:#d9efe0;color:#2a6b3c}.chip.danger{background:#fbd9d4;color:#a3281a}
.box{background:#fff;border-radius:14px;padding:12px 16px;margin:12px 0}.box h2{font-size:13px;color:#789;margin:0 0 4px}
.box p{margin:0;font-size:16px}.hot{background:#fff1ef;border:1px solid #f3b3aa}
audio{width:100%;margin:8px 0}
.btn{display:inline-block;background:#2585c4;color:#fff;border:0;border-radius:99px;padding:10px 22px;font-size:15px;text-decoration:none;cursor:pointer}
.btn.sub2{background:#fff;color:#c0392b;border:1px solid #e3b0aa;font-size:13px;padding:6px 14px}
.empty{color:#789;text-align:center;padding:40px 0}
nav{position:fixed;left:0;right:0;bottom:0;background:#fff;border-top:1px solid #d6e4ec;display:flex;justify-content:space-around;padding:8px 0 12px}
nav a{color:#789;text-decoration:none;font-size:12px;text-align:center;flex:1}
nav a.on{color:#2585c4;font-weight:700}
nav i{position:relative;font-style:normal}
nav i b{position:absolute;top:-10px;right:-18px;background:#ee6352;color:#fff;border-radius:99px;font-size:10px;padding:0 6px}
"""


def layout(title, body, active="", refresh=0):
    unread = sum(1 for r in RECORDS if not r.get("read"))
    badge = f"<b>{unread}</b>" if unread else ""
    items = [("ホーム", "/", "home", False), ("AI相談", SITE + "/chat", "", True),
             ("音声相談", "/voice", "voice", False), ("相談窓口", SITE + "/services", "", True),
             ("予約状況", SITE + "/bookings", "", True)]
    nav = ""
    for label, href, key, ext in items:
        on = " class='on'" if key and key == active else ""
        tgt = " target='_blank' rel='noopener'" if ext else ""
        lab = f"<i>{label}{badge}</i>" if key == "voice" else label
        nav += f"<a href='{href}'{on}{tgt}>{lab}</a>"
    meta = f"<meta http-equiv='refresh' content='{refresh}'>" if refresh else ""
    page = (f"<!doctype html><html lang='ja'><head><meta charset='utf-8'>"
            f"<meta name='viewport' content='width=device-width,initial-scale=1'>{meta}"
            f"<title>{esc(title)}｜おせっかいさん</title><style>{CSS}</style></head><body>"
            f"<header><a href='/'>おせっかいさん</a></header><main>{body}</main><nav>{nav}</nav></body></html>")
    return Response(page, mimetype="text/html; charset=utf-8")


def chips(r):
    out = ""
    for t in r.get("tags", []):
        out += f"<span class='chip'>{esc(t)}</span>"
    if r["kind"] == "danger":
        out += "<span class='chip danger'>あぶない言葉</span>"
    out += ("<span class='chip done'>確認済み</span>" if r.get("read")
            else "<span class='chip new'>未確認</span>")
    return out


# ================= サーバーなしで見られる履歴ページ =================
# 記録が増えたり変わったりするたびに data/history.html を作り直します。
# サーバーを止めていても、このファイルをダブルクリックすればブラウザで見られます(録音も再生できます)。
HISTORY_HTML = r"""<!doctype html><html lang="ja"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>音声相談の履歴｜おせっかいさん</title>
<style>__CSS__ nav{display:none} main{padding-bottom:40px}</style></head><body>
<header><a href="#">おせっかいさん</a></header><main id="app"></main>
<script>
const R = __DATA__;
const SAVED = "__SAVED__";
const W = "月火水木金土日";
const esc = s => String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
function ft(ts){const d=new Date(ts*1000);return (d.getMonth()+1)+"月"+d.getDate()+"日("+W[(d.getDay()+6)%7]+") "+String(d.getHours()).padStart(2,"0")+":"+String(d.getMinutes()).padStart(2,"0");}
function fd(s){s=Math.round(s);return Math.floor(s/60)+":"+String(s%60).padStart(2,"0");}
function title(r){return r.heard.length<=22?r.heard:r.heard.slice(0,22)+"…";}
function chips(r){
  let o=(r.tags||[]).map(t=>"<span class='chip'>"+esc(t)+"</span>").join("");
  if(r.kind==="danger") o+="<span class='chip danger'>あぶない言葉</span>";
  return o;
}
function render(){
  const app=document.getElementById("app");
  const id=location.hash.slice(1);
  const r=R.find(x=>x.id===id);
  if(r){
    const hot = r.kind==="danger" ? "<div class='box hot'><h2>相談窓口</h2><p>__HOTLINE__</p></div>" : "";
    app.innerHTML = "<p><a href='#'>← 音声相談の履歴</a></p><h1>"+esc(title(r))+"</h1>"
      + "<div class='meta'>"+ft(r.ts)+"・"+fd(r.duration)+"・"+esc(r.device||"M5Stack")+"</div><div>"+chips(r)+"</div>"
      + "<audio controls preload='none' src='wav/"+r.id+".wav'></audio>"
      + "<div class='box'><h2>文字起こし</h2><p>"+esc(r.heard)+"</p></div>"
      + "<div class='box'><h2>おせっかいさんの返事</h2><p>"+esc(r.reply)+"</p></div>"+hot;
  } else {
    let rows = R.map(x => "<a class='card "+x.kind+"' href='#"+x.id+"'><b>"+esc(title(x))+"</b>"
      + "<div class='meta'>"+ft(x.ts)+"・"+fd(x.duration)+"・"+esc(x.device||"M5Stack")+"</div><div>"+chips(x)+"</div></a>").join("");
    if(!rows) rows="<p class='empty'>まだ相談はありません。</p>";
    app.innerHTML = "<h1>音声相談の履歴</h1><p class='sub'>保存した履歴です（"+SAVED+" 時点・サーバーなしで見られます）。</p>"+rows;
  }
  window.scrollTo(0,0);
}
window.addEventListener("hashchange", render);
render();
</script></body></html>"""


def export_static():
    try:
        data = json.dumps(RECORDS, ensure_ascii=False).replace("</", "<\\/")
        page = (HISTORY_HTML.replace("__CSS__", CSS).replace("__DATA__", data)
                .replace("__SAVED__", time.strftime("%Y年%m月%d日 %H:%M")).replace("__HOTLINE__", html.escape(HOTLINE)))
        path = os.path.join(DATA_DIR, "history.html")
        with open(path + ".tmp", "w", encoding="utf-8") as f:
            f.write(page)
        os.replace(path + ".tmp", path)
    except Exception as e:                              # 履歴ページが作れなくても、本体は止めない
        print("history.html を作れませんでした:", e)


def push_record(rec):
    """記録(文字だけ。録音は送らない)をLovableのアプリに送る。失敗してもM5の動きには影響しない"""
    if not PUSH_URL:
        return

    def run():
        try:
            keys = ("id", "ts", "duration", "heard", "kind", "tags", "short", "reply", "device")
            body = json.dumps({k: rec[k] for k in keys}, ensure_ascii=False).encode("utf-8")
            req = urllib.request.Request(
                PUSH_URL, data=body, method="POST",
                headers={"Content-Type": "application/json; charset=utf-8",
                         "Authorization": "Bearer " + PUSH_TOKEN})
            with urllib.request.urlopen(req, timeout=15) as r:
                print("Lovableに送りました:", r.status)
        except Exception as e:
            print("Lovableに送れませんでした:", e)

    threading.Thread(target=run, daemon=True).start()


# ================= M5からの受け口 =================
app = Flask(__name__)


@app.after_request
def cors(resp):
    # 別のページ(たとえばLovableのアプリ)から /api/ を読めるようにする
    if request.path.startswith("/api/") or request.path == "/ping":
        resp.headers["Access-Control-Allow-Origin"] = "*"
        resp.headers["Access-Control-Allow-Methods"] = "GET, POST, OPTIONS"
        resp.headers["Access-Control-Allow-Headers"] = "Content-Type"
        resp.headers["Access-Control-Allow-Private-Network"] = "true"
    return resp


@app.get("/ping")
def ping():
    LAST_M5[0] = time.time()
    return "ok"


@app.post("/audio")
def audio():
    LAST_M5[0] = time.time()
    pcm = request.get_data()
    rate = int(request.headers.get("X-Sample-Rate", "16000"))
    dur = len(pcm) / 2 / rate
    print(f"\n--- 音声を受信: {len(pcm)} bytes ({dur:.1f}秒) ---")

    text = transcribe(pcm)
    if not text:
        print("(聞き取れませんでした)")
        return Response("0\n\n", mimetype="text/plain; charset=utf-8")
    print("聞こえた:", text)

    kind = classify(text)
    short, long_ = random.choice(REPLIES[kind])
    print(f"[{KIND_LABEL[kind]}] {long_}")

    rid = time.strftime("%Y%m%d_%H%M%S")
    while find(rid):                                   # 同じ秒に2件きたとき用
        rid += "0"
    save_wav(pcm, rate, rid)
    rec = {"id": rid, "ts": time.time(), "duration": round(dur, 1), "heard": text,
           "kind": kind, "tags": topics_of(text), "short": short, "reply": long_,
           "device": "M5Stack", "read": False}
    with db_lock:
        RECORDS.insert(0, rec)
        save_db()
        export_static()
    push_record(rec)

    if SPEAK:
        subprocess.Popen(["say", "-v", SAY_VOICE, long_])
    heard = "" if kind == "danger" else one_line(text)
    return Response(f"{KIND_CODE[kind]}\n{heard}\n{one_line(short)[:60]}",
                    mimetype="text/plain; charset=utf-8")


# ================= ミニアプリ「おせっかいさん」 =================
APP_HTML = os.path.join(BASE, "osekkai_app.html")


@app.get("/")
def home():
    # 新しいアプリ(osekkai_app.html)。無ければ、前のミニアプリのホームを出す
    if os.path.exists(APP_HTML):
        with open(APP_HTML, encoding="utf-8") as f:
            return Response(f.read(), mimetype="text/html; charset=utf-8")
    return layout("ホーム", "<h1>おせっかいさん</h1><p class='sub'><a href='/voice'>音声相談を見る</a></p>", "home")


@app.get("/voice")
def voice_list():
    rows = ""
    for r in RECORDS:
        rows += (f"<a class='card {r['kind']}' href='/voice/{r['id']}'><b>{esc(title_of(r))}</b>"
                 f"<div class='meta'>{fmt_time(r['ts'])}・{fmt_dur(r['duration'])}・{esc(r.get('device', 'M5Stack'))}</div>"
                 f"<div>{chips(r)}</div></a>")
    if not rows:
        rows = "<p class='empty'>まだ相談はありません。<br>M5Stackで「話す」を押して話しかけてね。</p>"
    body = ("<h1>音声相談の履歴</h1><p class='sub'>M5Stackに話しかけた内容が、ここに届きます。</p>" + rows)
    return layout("音声相談の履歴", body, "voice", refresh=5)


@app.get("/voice/<rid>")
def voice_detail(rid):
    r = find(rid)
    if not r:
        abort(404)
    if not r.get("read"):
        with db_lock:
            r["read"] = True
            save_db()
            export_static()
    hot = (f"<div class='box hot'><h2>相談窓口</h2><p>{esc(HOTLINE)}</p></div>"
           if r["kind"] == "danger" else "")
    body = (f"<p><a href='/voice'>← 音声相談の履歴</a></p><h1>{esc(title_of(r))}</h1>"
            f"<div class='meta'>{fmt_time(r['ts'])}・{fmt_dur(r['duration'])}・{esc(r.get('device', 'M5Stack'))}</div>"
            f"<div>{chips(r)}</div>"
            f"<audio controls preload='none' src='/api/records/{r['id']}/audio'></audio>"
            f"<div class='box'><h2>文字起こし</h2><p>{esc(r['heard'])}</p></div>"
            f"<div class='box'><h2>おせっかいさんの返事</h2><p>{esc(r['reply'])}</p></div>{hot}"
            f"<form method='post' action='/voice/{r['id']}/delete' "
            f"onsubmit=\"return confirm('この記録と録音を消します。よろしいですか？')\">"
            f"<button class='btn sub2'>この記録を消す</button></form>")
    return layout("音声相談", body, "voice")


@app.post("/voice/<rid>/delete")
def voice_delete(rid):
    r = find(rid)
    if r:
        with db_lock:
            RECORDS.remove(r)
            save_db()
            export_static()
        try:
            os.remove(wav_path(rid))
        except FileNotFoundError:
            pass
    return redirect("/voice")


# ================= 他のアプリから読むためのAPI =================
def public(r):
    d = dict(r)
    d["audio_url"] = f"/api/records/{r['id']}/audio"
    return d


@app.get("/api/status")
def api_status():
    ago = (time.time() - LAST_M5[0]) if LAST_M5[0] else None
    unread = sum(1 for r in RECORDS if not r.get("read"))
    return Response(json.dumps({"m5_ago": ago, "unread": unread}), mimetype="application/json")


@app.post("/api/chat")
def api_chat():
    text = ((request.get_json(silent=True) or {}).get("text") or "").strip()
    if not text:
        abort(400)
    kind = classify(text)
    reply = random.choice(REPLIES[kind])[1]
    return Response(json.dumps({"kind": kind, "reply": reply}, ensure_ascii=False),
                    mimetype="application/json; charset=utf-8")


@app.get("/api/records")
def api_records():
    return Response(json.dumps([public(r) for r in RECORDS], ensure_ascii=False),
                    mimetype="application/json; charset=utf-8")


@app.get("/api/records/<rid>")
def api_record(rid):
    r = find(rid)
    if not r:
        abort(404)
    return Response(json.dumps(public(r), ensure_ascii=False), mimetype="application/json; charset=utf-8")


@app.get("/api/records/<rid>/audio")
def api_audio(rid):
    if not find(rid) or not os.path.exists(wav_path(rid)):
        abort(404)
    return send_file(wav_path(rid), mimetype="audio/wav", conditional=True)


@app.post("/api/records/<rid>/read")
def api_read(rid):
    r = find(rid)
    if not r:
        abort(404)
    with db_lock:
        r["read"] = True
        save_db()
        export_static()
    return Response('{"ok":true}', mimetype="application/json")


if __name__ == "__main__":
    export_static()
    print("Lovableへの送信:", "オン" if PUSH_URL else "オフ")
    print("サーバーなしで見る履歴: " + os.path.join(DATA_DIR, "history.html"))
    print(f"起動しました。 http://localhost:{PORT}/voice を開くと、音声相談の履歴が見られます")
    app.run(host="0.0.0.0", port=PORT, threaded=True)
