#!/usr/bin/env python3
"""
@file km3_webui.py
@brief /root/test 八模块测试程序的简化 Web 控制台。
@note 只调用 km3_tui.sh，不改动各模块程序；关闭页面不会停止模块。
"""

import json
import fcntl
import tempfile
from contextlib import contextmanager
import math
import os
import re
import subprocess
import sys
import time
import secrets
from collections import deque
from threading import Lock
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

import km3_serial_telemetry as serial_telemetry

BASE = "/root/test"
TUI = "/root/test/km3_tui.sh"
SESSION = "km3test"
GYRO_LOG = "/root/test/docs/wtgahrs02a_attitude.txt"
PMP_LOG = "/root/test/docs/pmp4010_操作记录.txt"
TRAVEL_DIR = os.environ.get("KM3_TEST_TRAVEL_DIR", "/run/km3-test-travel")
TRAVEL_AXES = {
    "im57": ("1",),
    "pmp": ("1", "2", "3", "4"),
    "ts5009": ("1", "2", "3", "4"),
}
TRAVEL_LIMIT_DIR = os.environ.get("KM3_TEST_LIMIT_DIR", BASE + "/.km3-travel-limits")
TRAVEL_AGE = 3.0
TRAVEL_LOCK = Lock()
IM57_ZERO_LOCK = Lock()
TRAVEL_PROGRAMS = {
    "im57": "im57ec20_step_test",
    "pmp": "pmp4010_lift_test",
    "ts5009": "ts5009_group_test",
}
TS5009_CONFIG = "/etc/km3/device.ts5009-overspeed-test.json"

MODULES = [
    {"id": "gyro", "name": "陀螺仪与传感器", "hint": "横滚Roll=左右倾斜；俯仰Pitch=前后倾斜；航向Yaw=朝向", "mode": "gyro", "send": False},
    {"id": "relay", "name": "继电器毛刷", "hint": "按键发送 1正转 / 2反转 / 3停止 / 0退出", "mode": "relay", "send": False},
    {"id": "pmp", "name": "PMP4010 机身抬降", "hint": "1伸出 / 2缩回 (1、2轴) · 3伸出 / 4缩回 (3、4轴) · 5全停 · 6全伸 · 7全缩 · 8单轴 · 9复位", "mode": "pmp", "send": False},
    {"id": "im57", "name": "IM57EC20 吊点", "hint": "距离填写毫米，再按方向执行", "mode": "im57", "send": False},
    {"id": "p65", "name": "P65MAX-S 关节电机", "hint": "1前失能 2前使能 3后失能 4后使能 5全失能 6全使能。使能与位置保持分别操作。", "mode": "terminal", "send": True, "placeholder": "菜单号"},
    {"id": "ts5009", "name": "TS5009-36B 四电机", "hint": "功能菜单 1刮伸 2刮缩 3刷伸 4刷缩 5停 6单轴 7四伸 8四缩 9复位", "mode": "ts5009", "send": False},
    {"id": "l7p", "name": "爬绳器 L7P", "hint": "填写速度（rpm）后按键正转 / 反转 / 停止", "mode": "l7p", "send": False},
    {"id": "hobbywing", "name": "风机电调", "hint": "填写油门值后执行，缓起缓停每 0.1 秒 50；停会先缓降到零再断开油门", "mode": "fan", "send": False},
]
MODULE_IDS = {m["id"] for m in MODULES}

HTML = r'''<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>KM3 八模块测试控制台</title>
<style>
  :root { --bg:#f5f6f8; --card:#fff; --line:#d8dce3; --text:#1f2329; --muted:#646a73; --accent:#2f6feb; --ok:#2e7d32; --off:#9aa0a6; }
  * { box-sizing:border-box; }
  body { margin:0; padding:18px; background:var(--bg); color:var(--text); font:14px/1.5 -apple-system,BlinkMacSystemFont,"Segoe UI","Microsoft YaHei",sans-serif; }
  h1 { font-size:20px; margin:0 0 4px; }
  .sub { color:var(--muted); margin-bottom:14px; }
  .gyro { flex:1; margin:6px 8px; padding:8px 10px; background:#fafbfc; border:1px solid var(--line); border-radius:6px; }
  .gyro-row { display:flex; align-items:baseline; justify-content:space-between; gap:10px; padding:3px 0; border-bottom:1px dashed #e5e7eb; }
  .gyro-row:last-child { border-bottom:none; }
  .gyro-label { color:var(--muted); font-size:12px; }
  .sensor-value { font-size:13px; text-align:right; overflow-wrap:anywhere; }
  .encoder-label { font-size:12px; color:var(--muted); }
  .encoder-entry { border-top:1px solid #eceef2; padding:3px 0 5px; }
  .encoder-entry .travel-row { border:0; }
  .encoder-actions { display:flex; flex-wrap:wrap; justify-content:flex-end; gap:4px; }
  .encoder-actions button { font-size:12px; }
  .encoder-result { margin-top:4px; overflow-wrap:anywhere; }
  .encoder-result:empty { display:none; }
  .gyro-value { font:600 16px/1.4 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  .gyro-rad { color:var(--muted); font-size:11px; margin-left:4px; }
  .gyro-status { margin-top:6px; color:var(--muted); font-size:11px; word-break:break-all; }
  .toolbar { display:flex; flex-wrap:wrap; gap:8px; align-items:center; margin-bottom:12px; }
  button { border:1px solid var(--line); background:var(--card); color:var(--text); border-radius:6px; padding:6px 12px; cursor:pointer; font-size:13px; }
  button:hover { border-color:var(--accent); color:var(--accent); }
  button.danger { color:#b3261e; }
  #msg { color:var(--muted); margin-left:8px; }
  #grid { display:grid; grid-template-columns:repeat(4,minmax(240px,1fr)); gap:12px; }
  @media (max-width:1200px) { #grid { grid-template-columns:repeat(2,minmax(240px,1fr)); } }
  @media (max-width:700px) { #grid { grid-template-columns:1fr; } }
  .card { background:var(--card); border:1px solid var(--line); border-radius:10px; display:flex; flex-direction:column; min-height:250px; overflow:hidden; }
  .card-head { display:flex; align-items:center; justify-content:space-between; padding:10px 12px; border-bottom:1px solid var(--line); }
  .card-title { font-weight:600; }
  .badge { font-size:12px; padding:2px 8px; border-radius:10px; background:#eef0f3; color:var(--off); }
  .badge.on { background:#e7f4e8; color:var(--ok); }
  .hint { padding:6px 12px 0; color:var(--muted); font-size:12px; min-height:34px; }
  .status-box, .last-box { margin:6px 10px; padding:8px 10px; background:#fafbfc; border:1px solid var(--line); border-radius:6px; min-height:48px; font-size:13px; word-break:break-word; }
  .last-box { color:#374151; }
  .travel { margin:6px 10px; padding:7px 9px; border:1px solid var(--line); border-radius:6px; }
  .travel-head, .travel-row { display:flex; align-items:center; justify-content:space-between; gap:6px; }
  .travel-row { min-height:29px; border-top:1px solid #eceef2; }
  .travel-row b { margin-left:auto; text-align:right; font-size:12px; font-variant-numeric:tabular-nums; white-space:pre-line; }
  .travel small { display:block; margin:3px 0; color:var(--muted); }
  .travel button { padding:3px 7px; white-space:nowrap; }
  .travel button:disabled { opacity:.55; cursor:default; }
  .travel-limit-input { width:5.5em; min-width:3em; margin-left:auto; border:1px solid var(--line); border-radius:4px; padding:3px; }
  .pmp-feedback { white-space:pre-line; }
  .pmp-command { font-weight:600; margin-bottom:4px; }
  .pmp-command:empty { display:none; }
  .pmp-feedback[data-state="fault"], .pmp-feedback[data-state="stop_unknown"] { color:#9b2721; }
  .pmp-feedback[data-state="arrived"], .pmp-feedback[data-state="reset"] { color:var(--ok); }
  .fields { display:flex; gap:6px; padding:8px 10px 0; }
  .field { flex:1; min-width:0; }
  .field.wide { flex:2; }
  .field label { display:block; color:var(--muted); font-size:11px; margin-bottom:2px; }
  .field input { width:100%; border:1px solid var(--line); border-radius:6px; padding:6px 8px; font-size:13px; }
  .action-row { display:flex; flex-wrap:wrap; gap:6px; padding:8px 10px 0; }
  .action-row button { flex:1; padding:6px 8px; white-space:nowrap; }
  pre.out { flex:1; margin:6px 8px; padding:8px; background:#fafbfc; border:1px solid var(--line); border-radius:6px; overflow:auto; max-height:150px; white-space:pre-wrap; word-break:break-all; font:12px/1.45 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  .foot { display:flex; gap:6px; padding:8px 10px 10px; margin-top:auto; border-top:1px solid var(--line); }
  .foot input { flex:1; min-width:0; border:1px solid var(--line); border-radius:6px; padding:6px 8px; font-size:13px; }
  .foot button { padding:6px 9px; white-space:nowrap; }
  .foot .stop { color:#b3261e; }
</style>
</head>
<body>
<h1>KM3 八模块测试控制台</h1>
<div class="sub">简化界面：各模块用按键或少量输入框操作；“启动 / 停”保留。关闭页面不会停止模块，结束时请点“全部停止”。仅限现场内网使用。</div>
<div class="toolbar">
  <button onclick="act('prep')">准备环境</button>
  <button onclick="act('init')">建会话</button>
  <button onclick="act('start_all')">全部启动</button>
  <button onclick="act('stop_all')" class="danger">全部停止</button>
  <button onclick="act('kill')" class="danger">结束会话</button>
  <button onclick="refresh()">刷新</button>
  <span id="msg"></span>
</div>
<div id="grid"></div>
<script>
const MODULES = __MODULES__;
const grid = document.getElementById('grid');
const msg = document.getElementById('msg');
let lastFanCommand = '暂无';
let pmpRequest = null;
let refreshSequence = 0;
let appliedRefresh = 0;

function setMsg(t) { msg.textContent = t || ''; }
function setText(el, v) { if (el && el.textContent !== v) el.textContent = v; }
function val(id) { const el = document.getElementById(id); return el ? el.value.trim() : ''; }
function isNumber(v) { return v !== '' && Number.isFinite(Number(v)); }
function isPositive(v) { return isNumber(v) && Number(v) > 0; }

function p65Actions(id) {
  if (id !== 'p65') return '';
  return '<div class="action-row">' +
    '<button id="p65-hold" onclick="holdP65()" disabled>四轴保持当前位置</button>' +
    '<button id="p65-read" onclick="send(\'p65\', \'7\')" disabled>读取状态</button></div>';
}

async function holdP65() {
  if (!window.confirm('四个关节将使能并保持各自当前位置。请确认机构已支撑、四轴已停稳。')) return;
  await send('p65', '8');
}

function footHtml(m) {
  const stop = m.id === 'hobbywing' ? 'stopFan()' : `act('stop','${m.id}')`;
  if (m.mode === 'terminal') {
    return `<div class="foot"><button onclick="act('start','${m.id}')">启动</button><input id="in-${m.id}" placeholder="${m.placeholder}" onkeydown="if(event.key==='Enter')sendCmd('${m.id}')"><button onclick="sendCmd('${m.id}')">发送</button><button class="stop" onclick="${stop}">停</button></div>`;
  }
  return `<div class="foot"><button onclick="act('start','${m.id}')">启动</button><button class="stop" onclick="${stop}">停</button></div>`;
}

const sensorLabels = {
  range1: '机身前超声波',
  range2: '机身后超声波',
  climate1: '控制端温湿度',
  climate2: '电源端温湿度',
  pressure: '液压',
};
const encoderCanIds = ['0x141', '0x142', '0x143', '0x144'];
const encoderBusy = new Set();

function bodyHtml(m) {
  if (m.mode === 'gyro') {
    return `<div class="gyro" id="gyro-values">` +
      `<div class="gyro-row"><span class="gyro-label">横滚角 Roll（左右倾斜）</span><span><b class="gyro-value" id="gyro-roll">--</b><span class="gyro-rad" id="gyro-roll-rad"></span></span></div>` +
      `<div class="gyro-row"><span class="gyro-label">俯仰角 Pitch（前后倾斜）</span><span><b class="gyro-value" id="gyro-pitch">--</b><span class="gyro-rad" id="gyro-pitch-rad"></span></span></div>` +
      `<div class="gyro-row"><span class="gyro-label">航向角 Yaw（朝向）</span><span><b class="gyro-value" id="gyro-yaw">--</b><span class="gyro-rad" id="gyro-yaw-rad"></span></span></div>` +
      `<div class="gyro-status" id="gyro-status">暂无数据</div>` +
      Object.entries(sensorLabels).map(([key, label]) =>
        `<div class="gyro-row"><span class="gyro-label">${label}</span><b class="sensor-value" id="sensor-${key}">—</b></div>`
      ).join('') + '</div>';
  }
  if (m.mode === 'relay') {
    return '<div class="status-box" role="status"><div id="status-relay">等待线圈回读</div>' +
      '<div class="travel-row"><span>正转组 · 输出 3</span><b id="relay-output-3">未知</b></div>' +
      '<div class="travel-row"><span>正转组 · 输出 5</span><b id="relay-output-5">未知</b></div>' +
      '<div class="travel-row"><span>反转组 · 输出 4</span><b id="relay-output-4">未知</b></div>' +
      '<div class="travel-row"><span>反转组 · 输出 6</span><b id="relay-output-6">未知</b></div></div>' +
      `<div class="action-row"><button onclick="send('relay','1')">正转</button><button onclick="send('relay','2')">反转</button><button onclick="send('relay','3')">停止</button><button onclick="send('relay','0')">退出</button></div>`;
  }
  if (m.mode === 'im57') {
    return `<div class="status-box" id="status-im57">当前状态：未知</div>` +
      `<div class="fields"><div class="field"><label for="dist-im57">距离（mm）</label><input id="dist-im57" inputmode="decimal" disabled></div>` +
      `<div class="field"><label for="velocity-im57">速度（脉冲/秒）</label><input id="velocity-im57" inputmode="numeric" disabled></div></div>` +
      `<div class="last-box" id="im57-limits"></div>` +
      `<div class="action-row"><button onclick="im57Move('1')">远离</button><button onclick="im57Move('2')">靠近</button><button onclick="send('im57','3')">停止</button></div>`;
  }
  if (m.mode === 'pmp') {
    return `<div class="fields">` +
      `<div class="field"><label>功能（菜单1~9）</label><input id="fn-pmp" placeholder="1" inputmode="numeric" oninput="singleAxisFields('pmp')"></div>` +
      `<div class="field"><label id="speed-label-pmp">速度（mm/s）</label><input id="speed-pmp" placeholder="5" inputmode="decimal"></div>` +
      `<div class="field"><label>行程（mm）</label><input id="dist-pmp" placeholder="20" inputmode="decimal"></div>` +
      `<div class="field"><label for="node-pmp">节点（仅单轴1~4）</label><input id="node-pmp" type="number" min="1" max="4" step="1" value="1" disabled></div>` +
      `</div><div class="action-row"><button onclick="runFields('pmp')">执行</button><button onclick="send('pmp','5')">全停</button><button onclick="send('pmp','9')">故障复位</button></div>` +
      '<div class="hint">单轴伸出速度（mm/s）：1 轴 −5，2 轴 +5，3 轴 +5，4 轴 −5。</div>' +
      `<div class="last-box"><div id="command-pmp" class="pmp-command" role="status"></div><div id="last-pmp" class="pmp-feedback">等待板端反馈</div></div>`;
  }
  if (m.mode === 'ts5009') {
    return `<div class="fields">` +
      `<div class="field"><label>功能（菜单1~9）</label><input id="fn-ts5009" placeholder="3" inputmode="numeric" oninput="singleAxisFields('ts5009')"></div>` +
      `<div class="field"><label id="speed-label-ts5009">速度（°/s）</label><input id="speed-ts5009" placeholder="50" inputmode="decimal"></div>` +
      `<div class="field"><label>圈数（圈）</label><input id="turns-ts5009" placeholder="0.1" inputmode="decimal"></div>` +
      `<div class="field"><label for="node-ts5009">节点（仅单轴1~4）</label><input id="node-ts5009" type="number" min="1" max="4" step="1" value="1" disabled></div>` +
      `</div><div class="action-row"><button onclick="runFields('ts5009')">执行</button><button onclick="send('ts5009','5')">全停</button><button onclick="send('ts5009','9')">清故障</button></div>` +
      `<div class="last-box" id="last-ts5009">上次操作：暂无</div>` +
      tsBrakeHtml() +
      '<div class="travel"><div class="travel-head"><strong>外接编码器实际圈数</strong></div>' +
      encoderCanIds.map(id => `<div class="encoder-entry">
        <div class="travel-row"><span class="encoder-label" id="encoder-port-${id}">${id}</span><b id="encoder-${id}">—</b></div>
        <div class="encoder-actions">
          <button id="encoder-recover-${id}" onclick="encoderAction('${id}', 'recover')" disabled>故障恢复</button>
          <button class="danger" id="encoder-zero-${id}" onclick="encoderAction('${id}', 'zero')" disabled>编码器归零</button>
        </div><small class="encoder-result" id="encoder-result-${id}" role="status"></small>
      </div>`).join('') + '</div>';
  }
  if (m.mode === 'l7p') {
    return `<div class="fields"><div class="field wide"><label>速度（rpm）</label><input id="speed-l7p" placeholder="30" inputmode="decimal"></div></div>` +
      `<div class="action-row"><button onclick="runL7p(1)">正转</button><button onclick="runL7p(2)">反转</button><button onclick="send('l7p','3')">停止</button></div>` +
      `<div class="status-box" id="status-l7p">当前状态：未知</div>`;
  }
  if (m.mode === 'fan') {
    return `<div class="fields"><div class="field wide"><label>油门值（0~8191）</label><input id="throttle-fan" placeholder="8191" inputmode="numeric"></div></div>` +
      `<div class="action-row"><button onclick="runFan()">执行</button></div>` +
      `<div class="status-box" id="status-hobbywing">上次命令：暂无</div>`;
  }
  return `<pre class="out" id="out-${m.id}"></pre>`;
}

const travelAxes = {
  im57: ['吊点'],
  pmp: ['前 1 轴', '前 2 轴', '后 3 轴', '后 4 轴'],
  ts5009: ['刮条 1 轴', '刮条 2 轴', '毛刷 3 轴', '毛刷 4 轴'],
};

let tsBrakeBusy = false;

function tsBrakeHtml() {
  const rows = ['全部四轴', ...travelAxes.ts5009].map((label, index) => {
    const axis = index ? String(index) : 'all';
    const prefix = index ? '' : '全部';
    return `<div class="travel-row"><span>${label}</span><div class="encoder-actions">
      <button type="button" data-ts-brake onclick="setTsBrake('${axis}', 'release')" aria-label="${label}释放抱闸" disabled>${prefix}松闸</button>
      <button type="button" data-ts-brake onclick="setTsBrake('${axis}', 'engage')" aria-label="${label}闭合抱闸" disabled>${prefix}合闸</button>
    </div></div>`;
  }).join('');
  return '<div class="travel"><div class="travel-head"><strong>抱闸控制</strong></div>' + rows +
    '<small id="ts-brake-result" role="status"></small></div>';
}

function updateTsBrake(running) {
  document.querySelectorAll('[data-ts-brake]').forEach(button => button.disabled = !running || tsBrakeBusy);
}

async function setTsBrake(axis, mode) {
  if (tsBrakeBusy) return;
  tsBrakeBusy = true;
  updateTsBrake(false);
  const result = document.getElementById('ts-brake-result');
  setText(result, '正在等待抱闸回读…');
  try {
    const reply = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify({action:'ts5009_brake', module:'ts5009', axis, mode})});
    const data = await reply.json();
    setText(result, data.message || data.error);
  } catch (error) {
    setText(result, '抱闸状态未确认，请回读状态');
  } finally {
    tsBrakeBusy = false;
    await refresh();
  }
}

function travelHtml(id) {
  const axes = travelAxes[id];
  if (!axes) return '';
  const group = id === 'pmp' ?
    '<button id="travel-all-' + id + '" onclick="resetTravel(\'' + id + '\', \'all\')" disabled>四轴硬件归零</button>' : '';
  const rows = axes.map((label, index) => {
    const axis = index + 1;
    return '<div class="travel-row"><span>' + label + '</span><b id="travel-value-' + id + '-' + axis + '">—</b>' +
      '<button id="travel-zero-' + id + '-' + axis + '" onclick="resetTravel(\'' + id + '\', \'' + axis + '\')" ' +
      'aria-label="' + label + '硬件归零" disabled>' + (id === 'ts5009' ? '驱动归零' : '硬件归零') + '</button></div>';
  }).join('');
  const title = '驱动硬件位置';
  const readback = '<button id="travel-read-' + id + '" onclick="readTravelState(\'' + id + '\')" disabled>回读状态</button>';
  return '<div class="travel"><div class="travel-head"><strong>' + title + '</strong>' + readback + group + '</div>' +
    '<small id="travel-status-' + id + '">等待读取状态</small>' + rows +
    '<div class="travel-row"><label for="travel-limit-' + id + '">最远端（' + (id === 'ts5009' ? '圈' : 'mm') + '）</label>' +
    '<input class="travel-limit-input" id="travel-limit-' + id + '" type="number" min="0" step="any" placeholder="未设置" oninput="this.dataset.edited=1">' +
    '<button onclick="saveTravelLimit(\'' + id + '\')">保存</button></div>' +
    '<small id="travel-read-result-' + id + '" role="status"></small>' +
    '<small id="travel-limit-state-' + id + '"></small><small id="travel-limit-event-' + id + '" role="status"></small></div>';
}

const travelReadBusy = new Set();

async function readTravelState(id) {
  if (travelReadBusy.has(id) || (id === 'im57' && travelResetting.has(id))) return;
  travelReadBusy.add(id);
  if (id === 'im57') document.getElementById('travel-zero-im57-1').disabled = true;
  const button = document.getElementById('travel-read-' + id);
  button.disabled = true;
  const info = document.getElementById('travel-read-result-' + id);
  setText(info, '正在回读驱动器…');
  try {
    const reply = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify({action:'read_travel_state', module:id})});
    const result = await reply.json();
    setText(info, result.message || result.error);
    if (!result.ok) setMsg(result.error || result.message);
  } catch (error) {
    setText(info, '状态回读未确认，请重新回读');
  } finally {
    travelReadBusy.delete(id);
    await refresh();
  }
}

async function saveTravelLimit(id) {
  const input = document.getElementById('travel-limit-' + id);
  if (!input.validity.valid) { setMsg('行程限值须为正数，留空可取消'); return; }
  const value = input.value === '' ? null : Number(input.value);
  if (value !== null && (!Number.isFinite(value) || value <= 0)) { setMsg('请填写大于 0 的行程上限'); return; }
  if (value === null && !window.confirm('取消此模块的行程上限？')) return;
  try {
    const response = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify({action:'set_travel_limit', module:id, value:value})});
    const result = await response.json();
    if (result.ok) delete input.dataset.edited;
    setMsg(result.message || result.error);
    await refresh();
  } catch (error) { setMsg('行程上限保存结果未确认'); }
}

function updateTravel(id, st, offline = false) {
  const axes = travelAxes[id];
  if (!axes) return;
  if (id === 'ts5009') updateTsBrake(!offline && !!st.running);
  const nodes = st.travel || {};
  const limit = st.limit || {};
  const input = document.getElementById('travel-limit-' + id);
  const readButton = document.getElementById('travel-read-' + id);
  readButton.disabled = offline || !(id === 'ts5009' ? st.running : limit.can_read) || travelReadBusy.has(id)
    || (id === 'im57' && travelResetting.has(id));
  if (limit.readback && !travelReadBusy.has(id)) setText(document.getElementById('travel-read-result-' + id), limit.readback);
  if (!offline && !input.dataset.edited) input.value = limit.value || '';
  const scope = limit.value ? '行程 0～' + limit.value + (id === 'ts5009' ? ' 圈' : ' mm') : '行程限位未启用';
  setText(document.getElementById('travel-limit-state-' + id),
    offline ? '限值状态读取失败' : limit.error || (limit.value && !limit.ready ?
      scope + '，请点「回读状态」确认硬件坐标' : scope));
  setText(document.getElementById('travel-limit-event-' + id), offline || limit.event === '—' ? '' : limit.event || '');
  let allZeroable = !!st.running;
  let available = 0;
  let latestLogTime = '';
  axes.forEach((_, index) => {
    const axis = index + 1;
    const sample = nodes[axis];
    const button = document.getElementById('travel-zero-' + id + '-' + axis);
    const canZero = !offline && st.running && (id === 'ts5009' || (sample && sample.can_zero !== false));
    button.disabled = !canZero || travelResetting.has(id) || (id === 'im57' && travelReadBusy.has(id));
    if (!canZero) allZeroable = false;
    if (sample) {
      ++available;
      if (sample.logged_at && sample.logged_at > latestLogTime) latestLogTime = sample.logged_at;
    }
    let text = '—';
    if (sample) {
      text = '未设零';
      if (sample.relative !== null) {
        const v = sample.relative;
        if (id === 'ts5009') {
          text = v.toFixed(6) + ' 圈 · ' + (v * 360).toFixed(3) + '°';
          if (Number.isFinite(sample.mm_per_turn)) text = '约 ' + (v * sample.mm_per_turn).toFixed(3) + ' mm · ' + text;
        } else {
          text = v.toFixed(3) + ' mm';
        }
      }
    }
    if (sample && sample.logged_at) text = '记录位置 ' + text;
    if (sample && !sample.hardware_zero && !sample.logged_at) {
      text += id === 'ts5009' ? '\n位置已读取，行程坐标待确认' : '\n坐标待回读';
    }

    setText(document.getElementById('travel-value-' + id + '-' + axis), text);
  });
  const group = document.getElementById('travel-all-' + id);
  if (group) group.disabled = !allZeroable || travelResetting.has(id);
  const hint = {
    im57: '远离为正',
    pmp: '伸出为正',
    ts5009: '伸出为正，毫米按每输出轴一圈的标定换算',
  }[id];
  setText(document.getElementById('travel-status-' + id), offline ? '网页状态读取失败' :
    !st.running ? '请先启动测试程序' :
    !available ? '等待编码器反馈' :
    latestLogTime ? '动作日志 ' + latestLogTime.slice(11) + ' · 到位后可按最近记录归零 · ' + hint :
    available < axes.length ? '部分轴暂无新反馈 · ' + hint : hint);
}

const travelResetting = new Set();
async function resetTravel(id, axis) {
  if (travelResetting.has(id) || (id === 'im57' && travelReadBusy.has(id))) return;
  const label = MODULES.find(m => m.id === id).name + (axis === 'all' ? '四轴' : ' · ' + travelAxes[id][Number(axis) - 1]);
  const detail = id === 'ts5009' ? '轴停稳后可写入。收到 ROM 回执后，重新给该驱动上电，再点回读状态。'
    : id === 'im57' ? '归零成功后会保存驱动运动参数。请确认机构已支撑并停稳，驱动可能进入使能状态。'
    : '请确认机构已支撑并停稳。驱动可能进入使能状态。';
  if (!window.confirm(label + '：将当前位置写入硬件零点？' + detail)) return;
  travelResetting.add(id);
  if (id === 'im57') {
    document.getElementById('travel-read-' + id).disabled = true;
    setMsg('吊点正在等待驱动归零、保存和位置回读…');
  }
  const group = document.getElementById('travel-all-' + id);
  if (group) group.disabled = true;
  travelAxes[id].forEach((_, index) => { document.getElementById('travel-zero-' + id + '-' + (index + 1)).disabled = true; });
  try {
    const r = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify({action:'zero_travel', module:id, axis:axis, confirmed:true})});
    const data = await r.json();
    setMsg(data.message || (data.ok ? label + ' · 已转发硬件归零，查看板端回读'
      : '归零失败：' + (data.error || data.stderr || '未知错误')));
  } catch (e) {
    setMsg('归零结果未确认：' + e);
  } finally {
    travelResetting.delete(id);
    await refresh();
  }
}

for (const m of MODULES) {
  const card = document.createElement('section');
  card.className = 'card';
  card.id = 'card-' + m.id;
  card.innerHTML =
    `<div class="card-head"><div class="card-title">${m.name}</div><div class="badge" id="badge-${m.id}">未启动</div></div>` +
    `<div class="hint">${m.hint}</div>` + p65Actions(m.id) + bodyHtml(m) + travelHtml(m.id) + footHtml(m);
  grid.appendChild(card);
}

function lastMatch(lines, re) {
  for (let i = lines.length - 1; i >= 0; --i) {
    const m = lines[i].match(re);
    if (m) return m;
  }
  return null;
}

function updateRelay(st, offline = false) {
  const report = st.running && lastMatch(st.lines || [],
    /^(?:RELAY_OUTPUT (\d+)$|启动回读位图=(\d+)|(?:正转|反转)：通道[34]吸合、[34]断开，回读确认。|停止：十路线圈已回读确认全部断开。|请输入数字并回车：[0-3]$|停止未确认|正在停止并退出|.*禁止继续吸合|(?:巡检|启动)发现(?:输出组合异常|通道3\/4同时吸合))/);
  let bits = null;
  let known = 0x3c;
  let status = offline ? '网页状态读取失败' : st.running ? '等待线圈回读' : '继电器测试未运行';
  if (report) {
    const message = report[0];
    if (report[1] !== undefined || report[2] !== undefined) {
      const bitmap = Number(report[1] === undefined ? report[2] : report[1]);
      if (bitmap >= 0 && bitmap <= 1023) bits = bitmap;
    } else if (message.startsWith('停止：')) {
      bits = 0;
    } else if (message.startsWith('正转：') || message.startsWith('反转：')) {
      bits = message.startsWith('正转：') ? 1 << 2 : 1 << 3;
      known = 0x0c;
    }
    status = bits === null ? '输出状态待确认' : '最近一次线圈回读';
  }
  setText(document.getElementById('status-relay'), status);
  for (const channel of [3, 5, 4, 6]) {
    const mask = 1 << (channel - 1);
    const state = bits === null || !(known & mask) ? '未知' : (bits & mask ? '吸合' : '断开');
    setText(document.getElementById('relay-output-' + channel), state);
  }
}

function im57Brief(lines) {
  const state = lastMatch(lines, /IM57_STATE (moving|done|rejected|fault|stopped|ready)\b/);
  if (state) {
    if (state[1] === 'moving') return '正在定位，到位前再次点击会提示忙';
    if (state[1] === 'stopped') return '已处理停止请求';
    if (state[1] === 'ready') return '吊点就绪';
    const done = lastMatch(lines, /IM57_DONE (-?\d+) ([\d.]+|-)/);
    if (state[1] === 'done' && done) return '已到位，实际位移 ' + (done[2] === '-' ? done[1] + ' 计数' : Number(done[2]) + ' mm');
    const detail = lastMatch(lines, /(动作拒绝：|故障：)[^\n]*/);
    return detail ? detail[0] : '吊点动作未完成，请查看测试日志';
  }
  const done = lastMatch(lines, /操作(\d+)[^\n]*到位完成[^\n]*实际位移=(-?\d+)/);
  return done ? '上次操作：操作' + done[1] + '，已到位，位移 ' + done[2] + ' 计数' : '当前状态：未知';
}

let im57CountsPerMm = 0;
function syncIm57Config(lines, running) {
  const config = lastMatch(lines, /IM57_CONFIG ([01]) (\d+)/);
  const inputs = lastMatch(lines, /IM57_INPUTS (\d+) (\d+)/);
  const scale = lastMatch(lines, /IM57_SCALE ([\d.eE+-]+)/);
  const distance = document.getElementById('dist-im57');
  const velocity = document.getElementById('velocity-im57');
  if (!running || (config && config[1] === '0')) im57CountsPerMm = 0;
  else if (scale) im57CountsPerMm = Number(scale[1]);
  distance.disabled = !running || !Number.isFinite(im57CountsPerMm) || im57CountsPerMm <= 0;
  velocity.disabled = !running;
  if (!running) {
    distance.value = '';
    velocity.value = '';
  } else {
    if (!distance.disabled && !distance.value) distance.value = '2';
    if (inputs && !velocity.value && inputs[2] !== '0') velocity.value = inputs[2];
  }
  setText(document.getElementById('im57-limits'), !running ? '' : distance.disabled ?
    '等待毫米换算配置。' : (config && config[2] !== '0' ? '速度上限 ' + config[2] + ' 脉冲/秒。' : ''));
}

let im57Submitting = false;
async function im57Move(direction) {
  if (travelResetting.has('im57')) { setMsg('吊点正在等待硬件归零确认'); return; }
  if (im57Submitting) { setMsg('上一条吊点指令正在确认'); return; }
  if (document.getElementById('dist-im57').disabled) { setMsg('请先确认吊点每圈位移配置'); return; }
  const distance = val('dist-im57');
  const velocity = val('velocity-im57');
  if (!isPositive(distance)) { setMsg('请填写大于 0 的毫米距离'); return; }
  if (!/^[0-9]+$/.test(velocity) || !isPositive(velocity)) { setMsg('请填写大于 0 的速度整数'); return; }
  im57Submitting = true;
  try { await send('im57', direction + ' ' + distance + ' --velocity ' + velocity); }
  finally { im57Submitting = false; }
}

function showPmpRequest(status) {
  const el = document.getElementById('command-pmp');
  if (!pmpRequest) { setText(el, ''); return; }
  const {command, note, after, sentAt} = pmpRequest;
  let text = note;
  if (status && sentAt) {
    if (typeof after === 'number' && status.feedback && status.feedback.event_offset > after) {
      text = '已转发，板端反馈已更新';
    } else if (!status.running) {
      text = '已转发，程序当前未运行，暂无新反馈';
    } else if (Date.now() - sentAt > 12000) {
      text = '已转发，12 秒内暂无新反馈';
    }
  }
  setText(el, command ? `指令 ${command} · ${text}` : text);
}

function updatePmp(st) {
  showPmpRequest(st);
  const f = st.feedback || {};
  const labels = {
    idle:'暂无本会话的动作反馈', preparing:'动作准备中', sent:'运动帧已下发，等待轴反馈',
    moving:'运动中', arrived:'已到位（编码器确认）', reset:'复位完成，四轴报警已清除',
    stopping:'快停检查中', stopped:'停止已确认', stop_unknown:'停止未确认', fault:'故障',
  };
  const rows = [];
  if (!st.running) rows.push('测试程序未运行，请先点启动');
  rows.push((st.running ? '板端状态 · ' : '最后记录 · ') + (labels[f.state] || labels.idle));
  if (f.detail) rows.push(f.detail);
  if (f.state === 'fault' && f.stop) {
    const stop = {checking:'检查中', confirmed:'已确认', unknown:'未确认'};
    rows.push('快停 · ' + stop[f.stop]);
  }
  if (f.distance_mm !== undefined) {
    const distance = f.distance_mm === null ? '持续运动' : `目标行程 ${f.distance_mm} mm`;
    rows.push(distance + ` · 设定速度 ${f.speed_mm_s} mm/s`);
  }
  for (const [axis, v] of Object.entries(f.nodes || {})) {
    const value = v.displacement_mm === undefined
      ? '最终位移和速度未确认'
      : `编码器位移 ${v.displacement_mm} mm · 实速 ${v.speed_mm_s} mm/s`;
    rows.push(`${axis} 号轴 · ${value}`);
  }
  if (f.time) rows.push('反馈时间 ' + f.time);
  const box = document.getElementById('last-pmp');
  box.dataset.state = f.state || 'idle';
  setText(box, rows.join('\n'));
}

function tsBrief(lines) {
  const prep = lastMatch(lines, /操作(\d+)开始准备：([^，]+)，目标速度=([\d.]+)°\/秒，目标距离=([\d.]+)输出轴圈/);
  if (!prep) {
    const stop = lastMatch(lines, /操作\d+结束：[^\n]*|故障停止/);
    return stop ? '上次操作：' + stop[0] : '上次操作：暂无';
  }
  const op = prep[1], label = prep[2], speed = prep[3], turns = prep[4];
  const done = lastMatch(lines, new RegExp('操作' + op + '到位确认（[^）]+）：[^\\n]*'));
  let result = '';
  if (done) {
    const nums = done[0].match(/节点(\d+)位移(-?[\d.]+)°\((-?[\d.]+)圈\)/g) || [];
    result = nums.map(x => x.replace('位移', ' 位移')).join('；');
  }
  const fault = lastMatch(lines, /故障停止|长时间无编码器位移|停止未确认/);
  return '上次操作：操作' + op + ' ' + label + '；速度 ' + speed + ' °/s；目标 ' + turns + ' 圈；' +
    (result ? result + '；' : '') + '结果：' + (fault ? fault[0] : (done ? '到位' : '进行中'));
}

function l7pBrief(lines) {
  const st = lastMatch(lines, /speed_rpm=(-?[\d.]+)[^\n]*alarm=0x([0-9A-Fa-f]+)[^\n]*run_state=0x([0-9A-Fa-f]+)/);
  if (!st) return '当前状态：未知';
  const run = parseInt(st[3], 16);
  const servo = (run & 2) ? '使能' : '失能';
  return '当前状态：速度 ' + st[1] + ' rpm；报警 0x' + st[2] + '；运行字 0x' + st[3] + '（伺服' + servo + '）';
}

function fanBrief(lines) {
  const hit = lastMatch(lines, /油门到位 (\d+) (\d+) (\d+) (\d+)/);
  if (hit) return '当前油门：CH1 ' + hit[1] + ' CH2 ' + hit[2] + '（已到位）';
  const mid = lastMatch(lines, /当前油门 (\d+) (\d+) (\d+) (\d+)/);
  if (mid) return '当前油门：CH1 ' + mid[1] + ' CH2 ' + mid[2] + '（斜坡中）';
  return '当前油门：暂无' + (lastFanCommand && lastFanCommand !== '暂无' ? '；上次命令：' + lastFanCommand : '');
}

function updateBrief(m, lines) {
  if (m.mode === 'im57') setText(document.getElementById('status-im57'), im57Brief(lines));
  if (m.mode === 'ts5009') setText(document.getElementById('last-ts5009'), tsBrief(lines));
  if (m.mode === 'l7p') setText(document.getElementById('status-l7p'), l7pBrief(lines));
  if (m.mode === 'fan') setText(document.getElementById('status-hobbywing'), fanBrief(lines));
}

function updateSensors(st) {
  const values = st.sensors || {};
  for (const key of Object.keys(sensorLabels)) {
    const sample = values[key] || {};
    let value = sample.status || '—';
    if (sample.status === 'OK') {
      if (key.startsWith('climate')) value = sample.temp_c.toFixed(1) + ' °C · ' + sample.humidity_rh.toFixed(1) + '% RH';
      else value = sample.value + (key === 'pressure' ? ' MPa' : ' mm');
    }
    setText(document.getElementById('sensor-' + key), value);
  }
}

function updateEncoders(st) {
  const values = st.encoders || {};
  for (const id of encoderCanIds) {
    const sample = values[id] || {};
    let value = sample.status || '—';
    if (sample.status === 'OK') value = sample.turns.toFixed(6) + ' 圈';
    if (sample.warnings && sample.warnings.length) value += '\n' + sample.warnings.join(' · ');
    const element = document.getElementById('encoder-' + id);
    element.title = Number.isInteger(sample.raw_whole_turns) ?
      '原始整圈计数 ' + sample.raw_whole_turns + '，单圈计数 ' + sample.single_turn +
        (sample.zero_wrap_shift ? '；已应用归零回绕修正' : '') : '';
    setText(element, value);
    setText(document.getElementById('encoder-port-' + id), id + (sample.port ? ' · ' + sample.port : ''));
    const available = Number.isInteger(sample.single_turn) && !encoderBusy.has(id);
    document.getElementById('encoder-recover-' + id).disabled = !available;
    document.getElementById('encoder-zero-' + id).disabled = !available || !!(sample.alarm_flags & 0x05);
  }
}

async function encoderAction(id, operation) {
  if (encoderBusy.has(id)) return;
  const label = document.getElementById('encoder-port-' + id).textContent;
  if (operation === 'zero' && !window.confirm(label +
      '：确认轴已停稳，且当前位置就是新的零点？此操作会改写编码器的单圈零点，并清零多圈计数。')) return;
  encoderBusy.add(id);
  document.getElementById('encoder-recover-' + id).disabled = true;
  document.getElementById('encoder-zero-' + id).disabled = true;
  const result = document.getElementById('encoder-result-' + id);
  setText(result, '操作中…');
  try {
    const r = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify({action:'encoder_' + operation, module:'ts5009', axis:id, confirmed:true})});
    const data = await r.json();
    setText(result, data.message || data.error || '操作结果未知');
  } catch (error) {
    setText(result, '操作结果未确认，请先核对读数');
  } finally {
    encoderBusy.delete(id);
    await refresh();
  }
}

async function refresh() {
  const sequence = ++refreshSequence;
  try {
    const r = await fetch('/api/status', {cache:'no-store'});
    const data = await r.json();
    if (sequence < appliedRefresh) return;
    appliedRefresh = sequence;
    for (const m of MODULES) {
      const st = data.modules[m.id] || {running:false, lines:[]};
      const badge = document.getElementById('badge-' + m.id);
      badge.textContent = st.running ? '运行中' : '未启动';
      badge.className = 'badge' + (st.running ? ' on' : '');
      updateTravel(m.id, st);
      if (m.mode === 'ts5009') updateEncoders(st);
      if (m.id === 'p65') {
        document.getElementById('p65-hold').disabled = !st.running;
        document.getElementById('p65-read').disabled = !st.running;
      }
      if (m.mode === 'gyro') {
        updateSensors(st);
        const g = st.values || {};
        const deg = (v) => g.available ? (v + ' °') : '--';
        const rad = (v) => g.available ? ('(' + v + ' rad)') : '';
        setText(document.getElementById('gyro-roll'), deg(g.roll_deg));
        setText(document.getElementById('gyro-pitch'), deg(g.pitch_deg));
        setText(document.getElementById('gyro-yaw'), deg(g.yaw_deg));
        setText(document.getElementById('gyro-roll-rad'), rad(g.roll_rad));
        setText(document.getElementById('gyro-pitch-rad'), rad(g.pitch_rad));
        setText(document.getElementById('gyro-yaw-rad'), rad(g.yaw_rad));
        const status = g.time ? ('时间 ' + g.time + ' 状态 ' + g.status + (g.error ? ' ' + g.error : '')) : '暂无数据';
        setText(document.getElementById('gyro-status'), status);
      } else if (m.mode === 'terminal') {
        const out = document.getElementById('out-' + m.id);
        setText(out, (st.lines || []).join('\n'));
        out.scrollTop = out.scrollHeight;
      } else if (m.mode === 'relay') {
        updateRelay(st);
      } else if (m.mode === 'pmp') {
        updatePmp(st);
      } else {
        updateBrief(m, st.lines || []);
        if (m.mode === 'im57') syncIm57Config(st.lines || [], st.running);
      }
    }
  } catch (e) {
    if (sequence < appliedRefresh) return;
    appliedRefresh = sequence;
    for (const id of Object.keys(travelAxes)) updateTravel(id, {}, true);
    document.getElementById('p65-hold').disabled = true;
    document.getElementById('p65-read').disabled = true;
    updateRelay({}, true);
    updateSensors({});
    updateEncoders({});
    setMsg('状态刷新失败：' + e);
  }
}

async function act(action, module) {
  try {
    const payload = {action: action};
    if (module) payload.module = module;
    const r = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify(payload)});
    const data = await r.json();
    const extra = data.stderr ? ('；提示：' + data.stderr.replace(/\n/g, ' ')) : '';
    setMsg(data.ok ? ('已执行：' + action + (module ? ' ' + module : '') + extra) : ('失败：' + (data.error || data.stderr || '未知错误')));
    await refresh();
  } catch (e) { setMsg('操作失败：' + e); }
}

async function send(id, command) {
  if (!command) return;
  const request = id === 'pmp' ? {command, note:'转发中'} : null;
  if (request) {
    pmpRequest = request;
    showPmpRequest();
  }
  try {
    const r = await fetch('/api/action', {method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify({action:'send', module:id, command:command})});
    const data = await r.json();
    const error = data.error || data.stderr || '未知错误';
    if (request && pmpRequest === request) {
      request.note = data.ok ? '已转发，等待板端反馈' : '转发失败 · ' + error;
      if (data.ok) {
        request.after = data.pmp_after;
        request.sentAt = Date.now();
      }
      showPmpRequest();
    }
    setMsg(data.ok ? (data.message || ('已向 ' + id + ' 发送：' + command)) : ('失败：' + error));
    await refresh();
  } catch (e) {
    if (request && pmpRequest === request) {
      request.note = '转发结果未确认 · ' + e;
      showPmpRequest();
    }
    setMsg('发送失败：' + e);
  }
}

async function sendCmd(id) {
  const el = document.getElementById('in-' + id);
  const command = el.value.trim();
  if (!command) return;
  el.value = '';
  if (command.toLowerCase() === 'stop') { await act('stop', id); return; }
  await send(id, command);
}

function singleAxisFields(id) {
  const single = Number(val('fn-' + id)) === (id === 'pmp' ? 8 : 6);
  document.getElementById('node-' + id).disabled = !single;
  const unit = id === 'pmp' ? 'mm/s' : '°/s';
  setText(document.getElementById('speed-label-' + id), single ? '速度（' + unit + '，正/负定方向）' : '速度（' + unit + '）');
}

async function runFields(id) {
  const fail = (message) => {
    setMsg(message);
    if (id === 'pmp') {
      pmpRequest = {note:'未发送 · ' + message};
      showPmpRequest();
    }
  };
  const fn = val('fn-' + id);
  if (!Number.isInteger(Number(fn)) || Number(fn) < 1 || Number(fn) > 9) { fail('功能须填 1~9'); return; }
  if (id === 'pmp' && [5, 9].includes(Number(fn))) { await send(id, String(Number(fn))); return; }
  const speedKey = id === 'pmp' ? 'speed-pmp' : 'speed-ts5009';
  const distKey = id === 'pmp' ? 'dist-pmp' : 'turns-ts5009';
  const speed = val(speedKey), dist = val(distKey);
  const single = Number(fn) === (id === 'pmp' ? 8 : 6);
  if (speed !== '' && (single ? (!isNumber(speed) || Number(speed) === 0) : !isPositive(speed))) { fail(single ? '单轴速度须为非零数，正/负决定方向' : '速度须为正数'); return; }
  if (dist !== '') {
    if (!isPositive(dist)) { fail('行程/圈数须为正数'); return; }
    if (speed === '') { fail('填写行程/圈数时也要填写速度'); return; }
  }
  if (single) {
    const node = val('node-' + id);
    if (!/^[1-4]$/.test(node)) { fail('单轴节点须填1~4的整数'); return; }
    let command = id === 'pmp' ? '8 ' + node + ' ' + (speed || '5') : '6 ' + node + ' ' + (Number(speed) < 0 ? '-' : '+');
    if (id === 'ts5009' && speed !== '') command += ' ' + Math.abs(Number(speed));
    if (dist !== '') command += ' ' + dist;
    await send(id, command);
    return;
  }
  let command = fn;
  if (speed !== '') command += ' ' + speed;
  if (dist !== '') command += ' ' + dist;
  await send(id, command);
}

async function runL7p(code) {
  const rpm = val('speed-l7p');
  if (!isPositive(rpm)) { setMsg('请先填写正的速度（rpm）'); return; }
  await send('l7p', code + ' ' + rpm);
}

async function runFan() {
  const throttle = val('throttle-fan');
  if (!isNumber(throttle) || Number(throttle) < 0 || Number(throttle) > 8191) { setMsg('油门值须为 0~8191'); return; }
  const command = throttle + ' ' + throttle + ' 0 0';
  lastFanCommand = command;
  await act('start', 'hobbywing');
  await send('hobbywing', command);
}

async function stopFan() {
  await act('stop', 'hobbywing');
}

refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>
'''

def run_tui(args, timeout=15):
    try:
        proc = subprocess.run([TUI] + args, cwd=BASE, capture_output=True, text=True, timeout=timeout)
        return {"ok": proc.returncode == 0, "rc": proc.returncode,
                "stdout": proc.stdout.strip(), "stderr": proc.stderr.strip()}
    except subprocess.TimeoutExpired:
        return {"ok": False, "rc": -1, "stdout": "", "stderr": "命令超时"}
    except Exception as exc:
        return {"ok": False, "rc": -1, "stdout": "", "stderr": str(exc)}

def test_program_running(module, executable):
    try:
        process = subprocess.run(["tmux", "display-message", "-p", "-t", SESSION + ":" + module,
                                  "#{pane_current_command}"], capture_output=True, text=True, timeout=2)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return process.returncode == 0 and os.path.basename(process.stdout.strip()) == executable


def send_im57(command):
    tokens = command.split()
    normalized = " ".join(tokens)
    if len(normalized) > 88 or not re.fullmatch(
            r"(?:[03]|[12](?: (?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)| --distance-counts [0-9]+)?(?: --velocity [0-9]+)?)", normalized):
        return {"ok": False, "error": "吊点命令须为 1/2 [距离mm 或 --distance-counts 正整数] [--velocity 正整数]，或 3 停、0 退出"}
    if not test_program_running("im57", "im57ec20_step_test"):
        return {"ok": False, "error": "吊点测试未在运行，请先启动"}
    request_id = secrets.token_hex(8)
    result = run_tui(["send", "im57", "@" + request_id + " " + normalized], 4)
    if not result.get("ok"):
        return result

    pattern = re.compile(r"\bIM57_ACK " + request_id + r" ([a-z_]+)\b")
    deadline = time.monotonic() + 2.5
    while time.monotonic() < deadline:
        pane = subprocess.run(["tmux", "capture-pane", "-p", "-J", "-S", "-300", "-t",
                               SESSION + ":im57"], capture_output=True, text=True, timeout=1)
        reply = pattern.search(pane.stdout)
        if reply:
            status = reply[1]
            if status == "accepted":
                return {"ok": True, "message": "吊点已受理，等到位反馈"}
            if status == "stop":
                return {"ok": True, "message": "吊点已收到停止请求，等待停止核对"}
            return {"ok": False, "error": {
                "busy": "吊点正在动作或停止，本次未受理",
                "uncalibrated": "毫米换算未配置，请核对吊点每圈位移",
                "velocity_limit": "速度须为正整数且不得超过允许范围",
                "invalid": "距离或速度无效",
            }.get(status, "吊点拒绝该指令")}
        time.sleep(0.08)
    return {"ok": False, "error": "吊点受理结果未确认，请先看动作状态；网页不会自动重发"}


PMP_PREP = re.compile(r"准备，速度=([\d.]+)mm/s，距离=(?:(\d+(?:\.\d+)?)mm|(持续))")
PMP_SAMPLE = re.compile(
    r"(?P<stage>过程|停止最终反馈) 节点(?P<axis>[1-4]) 状态=0x[\da-fA-F]+ "
    r"编码器=(?P<position>-?\d+) 实测速度=(?P<speed>-?[\d.]+)mm/s "
    r"目标计数=-?\d+ 本次位移=(?P<displacement>-?[\d.]+)mm"
)
PMP_SCALE = re.compile(r"节点([1-4])实际比例=([\d.]+)计数/mm，606C单位码=\d+")
PMP_OPERATION = re.compile(r"操作(\d+)(.+)")


def pmp_log_offset():
    try:
        return os.stat(PMP_LOG).st_size
    except FileNotFoundError:
        return 0
    except OSError:
        return None


def pmp_feedback(path=None):
    result = {"state": "idle", "nodes": {}, "event_offset": 0}
    try:
        with open(path or PMP_LOG, "rb") as handle:
            size = os.fstat(handle.fileno()).st_size
            offset = max(0, size - 128 * 1024)
            handle.seek(offset)
            data = handle.read(size - offset)
    except OSError:
        return result

    # Ignore a partial line at either end of the snapshot.
    if offset:
        first_line = data.find(b"\n") + 1
        offset += first_line
        data = data[first_line:]
    for raw in data.split(b"\n")[:-1]:
        offset += len(raw) + 1
        if len(raw) < 21 or raw[19:20] != b" ":
            continue
        stamp = raw[:19].decode("ascii", errors="replace")
        line = raw[20:].decode("utf-8", errors="replace").rstrip("\r")
        if line.startswith("新会话："):
            result = {"state": "idle", "nodes": {}}
        elif line.startswith("四节点故障复位完成："):
            result = {"state": "reset", "nodes": {}}
        elif line.startswith("故障："):
            if result["state"] not in ("preparing", "sent", "moving", "stopping"):
                result = {"nodes": {}}
            detail = line[len("故障："):].split("；会话锁止", 1)[0]
            if re.search(r"603F=0x2312\b", detail, re.IGNORECASE):
                detail = "电机堵转 · " + detail
            result.update(state="fault", detail=detail)
        elif line.startswith(("停止已由", "停止未确认")):
            confirmed = line.startswith("停止已由")
            result["stop"] = "confirmed" if confirmed else "unknown"
            if result["state"] != "fault":
                result["state"] = "stopped" if confirmed else "stop_unknown"
        elif result.get("stop") == "checking" and re.fullmatch(r"节点[1-4]最终速度/路程未知", line):
            result["nodes"][line[2]] = {}
            continue
        else:
            motion = PMP_OPERATION.fullmatch(line)
            if not motion:
                continue
            operation = int(motion[1])
            event = motion[2].strip()
            prep = PMP_PREP.fullmatch(event)
            sample = PMP_SAMPLE.match(event)
            if prep:
                result = {
                    "state": "preparing", "operation": operation, "nodes": {},
                    "speed_mm_s": float(prep[1]),
                    "distance_mm": float(prep[2]) if prep[2] else None,
                }
            elif event.startswith("整组运动帧已连续下发"):
                result.update(state="sent", operation=operation)
            elif event == "编码器连续反馈到位完成":
                result.update(state="arrived", operation=operation)
            elif event.startswith("全组快停："):
                result["stop"] = "checking"
                if result["state"] != "fault":
                    result.update(state="stopping", detail=event)
            elif sample:
                if result.get("operation") != operation:
                    result.update(operation=operation, nodes={})
                if sample["stage"] == "过程" and result["state"] in ("idle", "sent", "preparing"):
                    result["state"] = "moving"
                result["nodes"][sample["axis"]] = {
                    "speed_mm_s": float(sample["speed"]),
                    "displacement_mm": float(sample["displacement"]),
                }
                result["time"] = stamp
                continue
            else:
                continue
        result.update(time=stamp, event_offset=offset)
    return result


def ts5009_mm_per_turn():
    try:
        with open(TS5009_CONFIG, encoding="utf-8") as handle:
            instances = json.load(handle)["instances"]
    except (OSError, ValueError, KeyError, TypeError):
        return {}
    scales = {}
    for instance in instances:
        if instance.get("model") != "ts5009_36b":
            continue
        try:
            lift = instance["model_options"]["lift"]
            scale = float(lift["runtime"]["ts5009"]["travel_mm_per_output_rev"])
            node = str(instance["address"])
        except (KeyError, TypeError, ValueError):
            continue
        if math.isfinite(scale) and scale > 0 and node in TRAVEL_AXES["ts5009"]:
            scales[node] = scale
    return scales


TS5009_MM_PER_TURN = ts5009_mm_per_turn()


def travel_sample(module, axis):
    try:
        with open(os.path.join(TRAVEL_DIR, f"{module}-{axis}"), encoding="ascii") as handle:
            fields = handle.read(256).split()
        pid, session, generation, stamp, position, scale = fields[:6]
        version = fields[6] if len(fields) > 6 else ""
        capable = version in ("1", "2", "3", "4", "5")
        hardware_capable = version in ("2", "3", "4", "5")
        hardware_zero = hardware_capable and fields[7:] == ["1"]
        readback_capable = version in ("3", "4", "5")
        pid, position = int(pid), int(position)
        age = time.monotonic() - float(stamp)
        scale = float(scale)
        if pid <= 1 or not 0 <= age <= TRAVEL_AGE or not math.isfinite(scale) or scale == 0:
            return None
        os.kill(pid, 0)
    except (OSError, ValueError):
        return None
    return {"sample": ((pid, session, generation, scale), position), "limit_capable": capable,
            "hardware_capable": hardware_capable, "hardware_zero": hardware_zero,
            "can_zero": version == "5" if module == "im57" else hardware_capable,
            "readback_capable": readback_capable and (module != "im57" or version == "5")}


def pmp_log_only_process():
    # An older tmux process can still report positions through its operation log.
    try:
        pane = subprocess.run(
            ["tmux", "display-message", "-p", "-t", SESSION + ":pmp", "#{pane_pid}"],
            capture_output=True, text=True, timeout=2, check=True,
        )
        with open("/proc/" + str(int(pane.stdout)) + "/stat", encoding="utf-8") as handle:
            pid = int(handle.read().rpartition(")")[2].split()[5])  # foreground process group
        if pid <= 1:
            return None
        proc = "/proc/" + str(pid)
        if os.path.basename(os.readlink(proc + "/exe").removesuffix(" (deleted)")) != TRAVEL_PROGRAMS["pmp"]:
            return None
        with open(proc + "/environ", "rb") as handle:
            if any(var.startswith(b"KM3_TEST_TRAVEL_DIR=") for var in handle.read().split(b"\0")):
                return None
        with open(proc + "/stat", encoding="utf-8") as handle:
            ticks = int(handle.read().rpartition(")")[2].split()[19])
        return pid, ticks
    except (OSError, ValueError, IndexError, subprocess.SubprocessError):
        return None


class PmpPositionLog:
    def __init__(self):
        self.file_id = None
        self.offset = 0
        self.reset_session()

    def reset_session(self):
        self.session = None
        self.positions = {}
        self.scales = {}
        self.settled = set()
        self.can_zero = False
        self.operation = None

    def read(self, process):
        try:
            with open(PMP_LOG, "rb") as handle:
                info = os.fstat(handle.fileno())
                file_id = info.st_dev, info.st_ino
                if file_id != self.file_id or info.st_size < self.offset:
                    self.file_id = file_id
                    self.offset = 0
                    self.reset_session()
                handle.seek(self.offset)
                for raw in handle:
                    if not raw.endswith(b"\n"):
                        break
                    self.offset += len(raw)
                    if raw[19:20] == b" ":
                        self.record(raw[:19].decode("ascii", errors="replace"),
                                    raw[20:].decode("utf-8", errors="replace").strip())
        except OSError:
            return {}
        if self.session is None:
            return {}
        offset, start = self.session
        process_start = time.time() - time.monotonic() + process[1] / os.sysconf("SC_CLK_TCK")
        if start + 2 < process_start:
            return {}
        return {
            axis: {
                "sample": ((self.file_id, offset, process, units_per_count), raw_position),
                "logged_at": stamp,
                "can_zero": self.can_zero and axis in self.settled,
            }
            for axis, (raw_position, units_per_count, stamp, _, _) in self.positions.items()
        }

    def record(self, stamp, line):
        if line.startswith("新会话："):
            self.reset_session()
            try:
                self.session = self.offset, time.mktime(time.strptime(stamp, "%Y-%m-%d %H:%M:%S"))
            except ValueError:
                pass
            return
        if self.session is None:
            return
        calibration = PMP_SCALE.fullmatch(line)
        if calibration:
            axis, value = calibration.groups()
            scale = float(value)
            self.scales[axis] = scale
            self.settled.discard(axis)
            self.can_zero = False
            return
        if line.startswith(("故障：", "四节点故障复位完成：", "停止未确认")):
            self.can_zero = False
            self.settled.clear()
            return
        if line.startswith("停止已由"):
            self.confirm(self.operation, "停止最终反馈")
            return
        motion = PMP_OPERATION.fullmatch(line)
        if not motion:
            return
        operation, event = motion[1], motion[2].strip()
        if PMP_PREP.fullmatch(event) or event.startswith(("整组运动帧已连续下发", "全组快停：")):
            self.operation = operation
            self.can_zero = False
        elif event == "编码器连续反馈到位完成":
            self.confirm(operation, "过程")
        else:
            sample = PMP_SAMPLE.match(event)
            if sample:
                axis, raw_position = sample["axis"], int(sample["position"])
                scale = self.scales.get(axis, 0)
                self.settled.discard(axis)
                self.can_zero = False
                if scale > 0 and math.isfinite(scale):
                    self.positions[axis] = raw_position, -1 / scale, stamp, operation, sample["stage"]
                else:
                    self.positions.pop(axis, None)

    def confirm(self, operation, stage):
        self.can_zero = True
        self.settled.update(axis for axis, sample in self.positions.items() if sample[3:] == (operation, stage))


PMP_POSITION_LOG = PmpPositionLog()


def travel_samples(module):
    samples = {}
    for axis in TRAVEL_AXES[module]:
        sample = travel_sample(module, axis)
        if sample is not None:
            samples[axis] = sample
    if module == "pmp" and not samples:
        process = pmp_log_only_process()
        if process is not None:
            return PMP_POSITION_LOG.read(process)
    return samples


def limit_path(module, suffix):
    return os.path.join(TRAVEL_LIMIT_DIR, module + suffix)


@contextmanager
def limit_config_lock(module):
    os.makedirs(TRAVEL_LIMIT_DIR, mode=0o700, exist_ok=True)
    fd = os.open(limit_path(module, ".lock"), os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "r+") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError("电机正在执行动作，请停稳后再修改限值或零点") from error
        yield


def read_limit_config(module):
    try:
        with open(limit_path(module, ".limit"), encoding="ascii") as handle:
            lines = handle.read(2048).splitlines()
    except FileNotFoundError:
        return 0, {}
    try:
        limit = float(lines[0])
        if not math.isfinite(limit) or limit < 0:
            raise ValueError
        zeros = {}
        for row in lines[1:]:
            axis, pid, session, generation, scale, zero = row.split()
            if axis not in TRAVEL_AXES[module] or axis in zeros or not math.isfinite(float(scale)) or float(scale) == 0:
                raise ValueError
            zeros[axis] = (int(pid), session, generation, float(scale)), int(zero)
        return limit, zeros
    except (ValueError, IndexError) as error:
        raise ValueError("板端行程限值文件无效") from error


def write_limit_config(module, value, zeros):
    with tempfile.NamedTemporaryFile(dir=TRAVEL_LIMIT_DIR, mode="w", encoding="ascii", delete=False) as handle:
        temp = handle.name
        try:
            handle.write(f"{value:.17g}\n")
            for axis, ((pid, session, generation, scale), position) in sorted(zeros.items()):
                handle.write(f"{axis} {pid} {session} {generation} {scale:.17g} {position}\n")
            handle.flush()
            os.fsync(handle.fileno())
            os.replace(temp, limit_path(module, ".limit"))
        finally:
            if os.path.exists(temp):
                os.unlink(temp)


def set_travel_limit(module, value):
    if module not in TRAVEL_AXES:
        return {"ok": False, "error": "未知行程限值模块"}
    if value is None:
        value = 0
    elif type(value) not in (int, float) or not math.isfinite(value) or value <= 0:
        return {"ok": False, "error": "请输入大于 0 的行程限值"}
    with TRAVEL_LOCK, limit_config_lock(module):
        _, zeros = read_limit_config(module)
        write_limit_config(module, value, zeros)
    return {"ok": True, "message": "行程限值已保存" if value else "行程限值已取消"}


def travel_feedback(module, lines, running):
    nodes = {}
    state = {"event": next((line.partition(" ")[2] for line in reversed(lines) if line.startswith("TRAVEL_LIMIT ")), "")}
    for line in reversed(lines):
        if line.startswith("TRAVEL_READBACK "):
            parts = line.split(maxsplit=3)
            if len(parts) == 4:
                state["readback"] = parts[3]
                break
    with TRAVEL_LOCK:
        samples = travel_samples(module) if running else {}
        try:
            value, _ = read_limit_config(module)
        except (OSError, ValueError) as error:
            state["error"] = str(error)
            value = 0
        state.update(value=value, can_read=any(data.get("readback_capable") for data in samples.values()),
                     ready=all(data.get("hardware_zero") for data in samples.values())
                     and len(samples) == len(TRAVEL_AXES[module]))
        for axis, data in samples.items():
            reference, position = data["sample"]
            if module == "im57" and not data.get("hardware_capable"):
                position = (position + 7995000) % 15990000 - 7995000
            nodes[axis] = {"relative": position * reference[-1], "hardware_zero": bool(data.get("hardware_zero")),
                           "can_zero": bool(data.get("can_zero" if module == "im57" else "hardware_capable"))}
            if module == "pmp":
                nodes[axis]["position_mm"] = position * reference[-1]
                if "logged_at" in data:
                    nodes[axis]["logged_at"] = data["logged_at"]
            if module == "ts5009" and axis in TS5009_MM_PER_TURN:
                nodes[axis]["mm_per_turn"] = TS5009_MM_PER_TURN[axis]
    return nodes, state


def read_travel_state(module):
    if module not in TRAVEL_AXES or not test_program_running(module, TRAVEL_PROGRAMS[module]):
        return {"ok": False, "error": "测试程序未运行"}
    if module == "im57" and IM57_ZERO_LOCK.locked():
        return {"ok": False, "error": "吊点正在归零，请等待本次结果"}
    if module != "ts5009":
        with TRAVEL_LOCK:
            if not any(data.get("readback_capable") for data in travel_samples(module).values()):
                return {"ok": False, "error": "请启动支持状态回读的新版测试程序并等待读数"}
    return test_command_reply(module, "read-state", "TRAVEL_READBACK", "状态回读")


def ts5009_brake(axis, mode):
    if axis not in ("all", *TRAVEL_AXES["ts5009"]) or mode not in ("release", "engage"):
        return {"ok": False, "error": "未知抱闸动作或轴"}
    if not test_program_running("ts5009", TRAVEL_PROGRAMS["ts5009"]):
        return {"ok": False, "error": "请先启动 TS5009 测试程序"}
    return test_command_reply("ts5009", f"brake {axis} {mode}", "TS5009_BRAKE", "抱闸操作")


def test_command_reply(module, command, marker, label, reply_timeout=8):
    token = secrets.token_hex(8)
    result = run_tui(["send", module, f"{command} {token}"], 3)
    if not result.get("ok"):
        return {"ok": False, "error": result.get("stderr") or f"{label}未发送"}
    pattern = re.compile(r"^" + re.escape(marker) + " " + token + r" (ok|error) (.+)$", re.M)
    deadline = time.monotonic() + reply_timeout
    while time.monotonic() < deadline:
        proc = subprocess.run(["tmux", "capture-pane", "-p", "-J", "-S", "-180", "-t", SESSION + ":" + module],
                              capture_output=True, text=True, timeout=2)
        match = pattern.search(proc.stdout)
        if match:
            return {"ok": match[1] == "ok", "message": match[2].strip()}
        time.sleep(.08)
    return {"ok": False, "error": f"未收到本次{label}回执，请检查测试程序"}


def zero_travel(module, axis):
    if module not in TRAVEL_AXES or (axis != "all" and axis not in TRAVEL_AXES[module]):
        return {"ok": False, "error": "未知模块或轴"}
    if not test_program_running(module, TRAVEL_PROGRAMS[module]):
        return {"ok": False, "error": "测试程序未运行"}
    if module == "ts5009":
        if axis == "all":
            return {"ok": False, "error": "TS5009 ROM 零点须逐轴确认"}
        return test_command_reply(module, "hardware-zero " + axis, "TS5009_ZERO", "驱动归零")
    if module == "im57":
        if not IM57_ZERO_LOCK.acquire(blocking=False):
            return {"ok": False, "error": "吊点正在归零，本次请求未执行"}
        try:
            with TRAVEL_LOCK:
                if not travel_samples(module).get("1", {}).get("can_zero"):
                    return {"ok": False, "error": "请启动支持归零回执的新版吊点测试程序并等待位置反馈"}
            return test_command_reply(module, "hardware-zero", "IM57_ZERO", "吊点硬件归零和保存", reply_timeout=35)
        finally:
            IM57_ZERO_LOCK.release()
    axes = TRAVEL_AXES[module] if axis == "all" else (axis,)
    with TRAVEL_LOCK:
        samples = travel_samples(module)
        if any(not samples.get(node, {}).get("hardware_capable") for node in axes):
            return {"ok": False, "error": "请启动新版测试程序并等待各轴位置反馈"}
    return run_tui(["send", module, "hardware-zero " + axis], 4)


def module_status():
    has_session = subprocess.run(["tmux", "has-session", "-t", SESSION],
                                 capture_output=True, text=True).returncode == 0
    windows = set()
    if has_session:
        proc = subprocess.run(["tmux", "list-windows", "-t", SESSION, "-F", "#{window_name}"],
                              capture_output=True, text=True)
        windows = {line.strip() for line in proc.stdout.splitlines() if line.strip()}

    result = {}
    for mod in MODULE_IDS:
        lines = []
        running = mod in windows
        if running and mod in TRAVEL_PROGRAMS:
            running = test_program_running(mod, TRAVEL_PROGRAMS[mod])
        elif running and mod == "p65":
            running = test_program_running(mod, "p65max_lift_test")
        elif running and mod == "relay":
            running = test_program_running(mod, "relay_brush")
        if mod in windows:
            proc = subprocess.run(["tmux", "capture-pane", "-p", "-J", "-S", "-", "-t", SESSION + ":" + mod],
                                  capture_output=True, text=True)
            lines = [line.rstrip() for line in proc.stdout.splitlines() if line.strip()][-120:]
        result[mod] = {"running": running, "lines": lines}
        if mod in TRAVEL_AXES:
            result[mod]["travel"], result[mod]["limit"] = travel_feedback(mod, lines, running)
        if mod == "gyro":
            result[mod]["values"] = gyro_latest()
            result[mod]["sensors"] = board_sensors(lines if running else ())
            for key in ("climate1", "climate2"):
                result[mod]["sensors"][key] = serial_telemetry.sample(key)
        elif mod == "ts5009":
            result[mod]["encoders"] = {axis: serial_telemetry.sample(axis) for axis in serial_telemetry.ENCODER_PORTS}
        elif mod == "pmp":
            result[mod]["feedback"] = pmp_feedback()
    return result


BOARD_SENSOR_READING = re.compile(r"KM3_SENSOR (range[12]|pressure) (\d+) (OK|ERR) (.+)")


def board_sensors(lines):
    values = {}
    now_us = time.monotonic_ns() // 1000
    for line in reversed(lines):
        match = BOARD_SENSOR_READING.fullmatch(line.strip())
        if not match or match[1] in values or not 0 <= now_us - int(match[2]) < 6_000_000:
            continue
        values[match[1]] = {"status": "OK", "value": match[4]} if match[3] == "OK" else {"status": match[4]}
    return values


def gyro_latest():
    empty = {"available": False, "time": "", "status": "无数据", "error": "",
             "roll_deg": "", "pitch_deg": "", "yaw_deg": "",
             "roll_rad": "", "pitch_rad": "", "yaw_rad": ""}
    try:
        with open(GYRO_LOG, "r", encoding="utf-8", errors="ignore") as handle:
            lines = deque(handle, maxlen=60)
    except OSError:
        return empty

    for raw in reversed(lines):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) < 14:
            continue
        stamp = parts[0] + " " + parts[1]
        if parts[13] == "OK" and len(parts) >= 14:
            return {
                "available": True, "time": stamp, "status": "OK", "error": "",
                "roll_deg": parts[6], "pitch_deg": parts[7], "yaw_deg": parts[8],
                "roll_rad": parts[9], "pitch_rad": parts[10], "yaw_rad": parts[11],
            }
        if parts[13] == "ERR":
            result = dict(empty)
            result["time"] = stamp
            result["status"] = "ERR"
            result["error"] = " ".join(parts[14:])
            return result
    return empty

class Handler(BaseHTTPRequestHandler):
    def _send(self, body, content_type, status=200):
        data = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _send_json(self, obj, status=200):
        self._send(json.dumps(obj, ensure_ascii=False), "application/json; charset=utf-8", status)

    def _read_json(self):
        length = int(self.headers.get("Content-Length", "0"))
        if length <= 0:
            return {}
        return json.loads(self.rfile.read(length).decode("utf-8"))

    def do_GET(self):
        path = urlparse(self.path).path
        if path in ("/", "/index.html"):
            page = HTML.replace("__MODULES__", json.dumps(MODULES, ensure_ascii=False))
            self._send(page, "text/html; charset=utf-8")
        elif path == "/api/status":
            self._send_json({"time": time.strftime("%H:%M:%S"), "modules": module_status()})
        else:
            self._send_json({"error": "not found"}, 404)

    def do_POST(self):
        path = urlparse(self.path).path
        if path != "/api/action":
            self._send_json({"error": "not found"}, 404)
            return
        try:
            payload = self._read_json()
            action = payload.get("action", "")
            module = payload.get("module", "")
            command = payload.get("command", "")

            if action in ("encoder_recover", "encoder_zero"):
                origin = self.headers.get("Origin")
                if (module != "ts5009" or payload.get("confirmed") is not True
                        or self.headers.get_content_type() != "application/json"
                        or (origin and urlparse(origin).netloc != self.headers.get("Host"))):
                    self._send_json({"ok": False, "message": "编码器操作未确认"}, 400)
                    return
                axis = str(payload.get("axis", ""))
                self._send_json(serial_telemetry.encoder_action(axis, action.removeprefix("encoder_")))
                return
            if action == "ts5009_brake":
                origin = self.headers.get("Origin")
                if (module != "ts5009" or self.headers.get_content_type() != "application/json"
                        or (origin and urlparse(origin).netloc != self.headers.get("Host"))):
                    self._send_json({"ok": False, "error": "抱闸请求无效"}, 400)
                    return
                self._send_json(ts5009_brake(str(payload.get("axis", "")), payload.get("mode")))
                return
            if action == "read_travel_state":
                self._send_json(read_travel_state(module))
                return
            if action == "set_travel_limit":
                origin = self.headers.get("Origin")
                if (self.headers.get_content_type() != "application/json" or
                        (origin and urlparse(origin).netloc != self.headers.get("Host"))):
                    self._send_json({"ok": False, "error": "行程限值请求无效"}, 400)
                    return
                self._send_json(set_travel_limit(module, payload.get("value")))
                return
            if action == "zero_travel":
                origin = self.headers.get("Origin")
                if (payload.get("confirmed") is not True or self.headers.get_content_type() != "application/json"
                        or (origin and urlparse(origin).netloc != self.headers.get("Host"))):
                    self._send_json({"ok": False, "error": "请确认硬件归零操作"}, 400)
                    return
                self._send_json(zero_travel(module, str(payload.get("axis", ""))))
                return
            if action in ("prep", "init", "kill"):
                args = [action]
                timeout = 40 if action == "prep" else 15
            elif action == "start_all":
                args = ["start", "all"]
                timeout = 30
            elif action == "stop_all":
                args = ["stop", "all"]
                timeout = 40
            elif action in ("start", "stop"):
                if module not in MODULE_IDS:
                    self._send_json({"ok": False, "error": "未知模块：" + str(module)})
                    return
                args = [action, module]
                timeout = 20
            elif action == "send":
                if module not in MODULE_IDS:
                    self._send_json({"ok": False, "error": "未知模块：" + str(module)})
                    return
                command = str(command)
                if not command or "\n" in command or "\r" in command:
                    self._send_json({"ok": False, "error": "命令不能为空或包含换行"})
                    return
                if module in TRAVEL_AXES:
                    tokens = command.split()
                    stopping = tokens and tokens[0] in (("0", "3") if module == "im57" else ("0", "5", "9"))
                    if module == "im57" and not stopping and IM57_ZERO_LOCK.locked():
                        self._send_json({"ok": False, "error": "吊点正在归零，动作指令未受理"})
                        return
                    if not stopping:
                        with TRAVEL_LOCK:
                            upper, _ = read_limit_config(module)
                            capable = any(data.get("hardware_capable") for data in travel_samples(module).values()) if upper else True
                        if not capable:
                            self._send_json({"ok": False, "error": "已设置行程限值，请启动新版测试程序并回读状态"})
                            return
                if module == "im57":
                    self._send_json(send_im57(command))
                    return
                args = ["send", module, command]
                timeout = 15
            else:
                self._send_json({"ok": False, "error": "未知操作：" + str(action)})
                return

            pmp_send = action == "send" and module == "pmp"
            pmp_after = pmp_log_offset() if pmp_send else None
            result = run_tui(args, timeout)
            if pmp_send and result["ok"]:
                result["pmp_after"] = pmp_after
            if action == "stop_all" or (action == "stop" and module == "hobbywing"):
                # 停完风机再直接补一次油门失能，防止窗口被关掉时漏发 0x55
                try:
                    subprocess.run([BASE + "/hobbywing_can", "can0", "--disable-ready"],
                                   capture_output=True, text=True, timeout=10)
                except Exception:
                    pass
            result["args"] = args
            self._send_json(result)
        except Exception as exc:
            self._send_json({"ok": False, "error": str(exc)}, 400)

    def log_message(self, fmt, *args):
        return

class WebServer(ThreadingHTTPServer):
    allow_reuse_address = True


def port_owner(port):
    """返回占用指定端口的进程名和 PID，查不到返回空"""
    try:
        out = subprocess.run(["ss", "-lptnH", "sport = :%d" % port],
                             capture_output=True, text=True, timeout=5).stdout
    except Exception:
        return "", ""
    for match in re.finditer(r'users:\(\("([^"]+)",pid=(\d+)', out):
        return match.group(1), match.group(2)
    return "", ""


if __name__ == "__main__":
    port = int(os.environ.get("KM3_WEBUI_PORT", "8080"))
    try:
        server = WebServer(("0.0.0.0", port), Handler)
    except OSError as exc:
        print("端口 %d 被占用：%s" % (port, exc), file=sys.stderr)
        name, pid = port_owner(port)
        if pid:
            print("占用进程：%s (PID %s)" % (name, pid), file=sys.stderr)
            print("确认是自己上次没关，就结束它：kill %s" % pid, file=sys.stderr)
        else:
            print("查占用：ss -lptn \"( sport = :%d )\"" % port, file=sys.stderr)
        print("或换端口：KM3_WEBUI_PORT=8081 python3 /root/test/km3_webui.py", file=sys.stderr)
        sys.exit(1)
    serial_telemetry.start()
    print("KM3 WebUI: http://0.0.0.0:%d" % port, flush=True)
    print("按 Ctrl+C 退出并释放端口", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("WebUI 正在退出...", flush=True)
    finally:
        server.server_close()
        print("WebUI 已退出，端口 %d 已释放" % port, flush=True)
