const strip = document.querySelector(".pulse");
const words = strip.querySelector(".words");
const canvas = strip.querySelector("canvas");
const pen = canvas.getContext("2d");
const reader = new TextDecoder();

const program = await fetch(new URL("pulse.wasm", import.meta.url));
const { instance } = await WebAssembly.instantiate(await program.arrayBuffer());
const blood = instance.exports;
blood.__wasm_call_ctors();

const POINTS = 20000;
const LETTERS = 200;
const clicks = blood.blood_alloc(blood.pulse_size(), 16) >>> 0;
const points = blood.blood_alloc(POINTS * 4, 16) >>> 0;
const letters = blood.blood_alloc(LETTERS, 16) >>> 0;
new Uint8Array(blood.memory.buffer, clicks, blood.pulse_size()).fill(0);

function stroke(colour, line) {
  pen.strokeStyle = colour;
  pen.beginPath();
  for (let i = 0; i < line.length; i += 2) pen.lineTo(line[i], line[i + 1]);
  pen.stroke();
}

function paint(now) {
  const { clientWidth: width, clientHeight: height } = canvas;
  const scale = window.devicePixelRatio || 1;
  canvas.width = Math.round(width * scale);
  canvas.height = Math.round(height * scale);
  pen.scale(scale, scale);
  pen.lineWidth = 3;
  pen.lineJoin = "round";
  stroke("#b3181e", [0, height * 0.6, width, height * 0.6]);
  const used = blood.pulse_outline(clicks, now, width, height, points, POINTS);
  stroke("#f0e8dc", new Float32Array(blood.memory.buffer, points, used));
}

function say(now) {
  const length = blood.pulse_words(clicks, now, letters, LETTERS);
  words.textContent = reader.decode(new Uint8Array(blood.memory.buffer, letters, length));
}

const seconds = () => performance.now() / 1000;
let isDrawing = false;

function draw() {
  const now = seconds();
  paint(now);
  say(now);
  isDrawing = Boolean(blood.pulse_running(clicks, now));
  if (isDrawing) requestAnimationFrame(draw);
  else setTimeout(() => say(seconds()), 1600);
}

function click(event) {
  blood.pulse_click(clicks, event.timeStamp / 1000);
  if (isDrawing) return;
  isDrawing = true;
  requestAnimationFrame(draw);
}

strip.addEventListener("pointerdown", click);
strip.addEventListener("keydown", (event) => {
  if (event.repeat || (event.key !== " " && event.key !== "Enter")) return;
  event.preventDefault();
  click(event);
});
strip.addEventListener("contextmenu", (event) => event.preventDefault());
new ResizeObserver(() => paint(seconds())).observe(canvas);
