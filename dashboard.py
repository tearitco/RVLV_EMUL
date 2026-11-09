#!/usr/bin/env python3
"""
RVLV_EMUL Live Framebuffer Dashboard
Runs rvemu periodically, dumps framebuffer, serves auto-refreshing HTML page.
"""

import subprocess
import threading
import time
import os
import signal
import sys
from http.server import HTTPServer, SimpleHTTPRequestHandler
from PIL import Image
import io

# Configuration
RVEMU_PATH = "/home/jb/Desktop/ele-desk+cal/1.RVEM/RVLV_EMUL/build/main"
KERNEL_PATH = "/home/jb/Desktop/ele-desk+cal/1.RVEM/RVLV_EMUL/buildroot/output/images/Image"
ROOTFS_PATH = "/home/jb/Desktop/ele-desk+cal/1.RVEM/RVLV_EMUL/buildroot/output/images/rootfs.ext2"
PPM_PATH = "/tmp/rvemu_fb.ppm"
PNG_PATH = "/tmp/rvemu_fb.png"
HTML_PATH = "/tmp/rvemu_dashboard.html"
PORT = 8080
REFRESH_INTERVAL = 2.0  # seconds between frame captures

# Global state
latest_png_bytes = None
png_lock = threading.Lock()
running = True

HTML_TEMPLATE = """<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>RVLV_EMUL Live Framebuffer</title>
    <style>
        body {{ font-family: monospace; background: #1a1a2e; color: #eaeaea; margin: 0; padding: 20px; }}
        h1 {{ color: #00d9ff; }}
        .container {{ max-width: 800px; margin: 0 auto; }}
        .status {{ background: #16213e; padding: 15px; border-radius: 8px; margin: 20px 0; border-left: 4px solid #00d9ff; }}
        .frame {{ border: 2px solid #333; border-radius: 8px; box-shadow: 0 4px 8px rgba(0,0,0,0.3); }}
        img {{ display: block; max-width: 100%; height: auto; }}
        .controls {{ margin: 20px 0; }}
        button {{ background: #00d9ff; color: #1a1a2e; border: none; padding: 10px 20px; border-radius: 4px; cursor: pointer; font-weight: bold; margin: 5px; }}
        button:hover {{ background: #00b8d4; }}
        button:disabled {{ background: #555; cursor: not-allowed; }}
        .log {{ background: #0f0f23; color: #00ff88; padding: 15px; border-radius: 8px; font-size: 12px; max-height: 200px; overflow-y: auto; }}
    </style>
</head>
<body>
    <div class="container">
        <h1>🖥️ RVLV_EMUL Live Framebuffer</h1>
        <div class="status">
            <strong>Status:</strong> <span id="status">Connecting...</span> |
            <strong>Frames:</strong> <span id="frameCount">0</span> |
            <strong>Last Update:</strong> <span id="lastUpdate">--</span>
        </div>
        <div class="controls">
            <button id="pauseBtn" onclick="togglePause()">⏸️ Pause</button>
            <button onclick="captureNow()">📸 Capture Now</button>
            <button onclick="location.reload()">🔄 Refresh Page</button>
        </div>
        <img class="frame" id="fbImage" src="/frame.png?t=0" alt="Framebuffer" onload="onLoad()" onerror="onError()">
        <div class="log" id="log"></div>
    </div>
    <script>
        let paused = false;
        let frameCount = 0;
        let lastUpdate = null;
        const img = document.getElementById('fbImage');
        const statusEl = document.getElementById('status');
        const frameCountEl = document.getElementById('frameCount');
        const lastUpdateEl = document.getElementById('lastUpdate');
        const pauseBtn = document.getElementById('pauseBtn');
        const logEl = document.getElementById('log');

        function log(msg) {
            const now = new Date().toLocaleTimeString();
            logEl.textContent = `[${now}] ${msg}\\n` + logEl.textContent;
            if (logEl.textContent.length > 5000) logEl.textContent = logEl.textContent.slice(0, 5000);
        }

        function onLoad() {
            frameCount++;
            lastUpdate = new Date();
            frameCountEl.textContent = frameCount;
            lastUpdateEl.textContent = lastUpdate.toLocaleTimeString();
            statusEl.textContent = '🟢 Live';
            log(`Frame ${frameCount} loaded (${img.naturalWidth}x${img.naturalHeight})`);
            if (!paused) scheduleNext();
        }

        function onError() {
            statusEl.textContent = '🔴 Error';
            log('Frame load error, retrying...');
            setTimeout(scheduleNext, 1000);
        }

        function scheduleNext() {
            if (!paused) {
                const timestamp = Date.now();
                img.src = `/frame.png?t=${timestamp}`;
            }
        }

        function togglePause() {
            paused = !paused;
            pauseBtn.textContent = paused ? '▶️ Resume' : '⏸️ Pause';
            statusEl.textContent = paused ? '⏸️ Paused' : '🟢 Live';
            if (!paused) scheduleNext();
        }

        function captureNow() {
            log('Manual capture requested...');
            img.src = `/frame.png?t=${Date.now()}`;
        }

        // Initial load
        log('Dashboard started, waiting for first frame...');
        scheduleNext();
    </script>
</body>
</html>"""

def run_rvemu_capture():
    """Run rvemu with --dump-fb and convert PPM to PNG."""
    global latest_png_bytes
    try:
        # Run rvemu with framebuffer dump
        cmd = [
            RVEMU_PATH,
            "--linux",
            "-k", KERNEL_PATH,
            "-f", ROOTFS_PATH,
            "--bootargs", "console=ttyS0,115200n8 root=/dev/vda rw",
            "-m", "256",
            "--max-inst", "5000000",
            "--dump-fb", PPM_PATH
        ]
        result = subprocess.run(cmd, capture_output=True, timeout=30)
        
        if os.path.exists(PPM_PATH):
            # Convert PPM to PNG using Pillow
            with Image.open(PPM_PATH) as img:
                # Scale up for visibility (80x80 -> 640x640)
                img = img.resize((img.width * 8, img.height * 8), Image.NEAREST)
                buf = io.BytesIO()
                img.save(buf, format='PNG')
                png_bytes = buf.getvalue()
                
                with png_lock:
                    global latest_png_bytes
                    latest_png_bytes = png_bytes
            return True
        return False
    except subprocess.TimeoutExpired:
        print("rvemu capture timeout")
        return False
    except Exception as e:
        print(f"Capture error: {e}")
        return False

def capture_loop():
    """Background thread: periodically capture framebuffer."""
    while running:
        run_rvemu_capture()
        time.sleep(REFRESH_INTERVAL)

class DashboardHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/' or self.path == '/dashboard':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            self.end_headers()
            self.wfile.write(HTML_TEMPLATE.encode())
        elif self.path.startswith('/frame.png'):
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Cache-Control', 'no-cache, no-store, must-revalidate')
            self.end_headers()
            with png_lock:
                if latest_png_bytes:
                    self.wfile.write(latest_png_bytes)
                else:
                    # Return a placeholder
                    img = Image.new('RGB', (640, 640), '#1a1a2e')
                    buf = io.BytesIO()
                    img.save(buf, format='PNG')
                    self.wfile.write(buf.getvalue())
        else:
            self.send_response(404)
            self.end_headers()
    
    def log_message(self, format, *args):
        pass  # Suppress default logging

def main():
    global running
    
    # Write HTML dashboard
    with open(HTML_PATH, 'w') as f:
        f.write(HTML_TEMPLATE)
    
    # Start capture thread
    capture_thread = threading.Thread(target=capture_loop, daemon=True)
    capture_thread.start()
    
    # Start HTTP server
    os.chdir("/tmp")
    server = HTTPServer(('', PORT), DashboardHandler)
    print(f"Dashboard running at http://localhost:{PORT}/")
    print(f"Framebuffer at http://localhost:{PORT}/frame.png")
    print("Press Ctrl+C to stop")
    
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down...")
    finally:
        running = False
        server.shutdown()

if __name__ == '__main__':
    main()