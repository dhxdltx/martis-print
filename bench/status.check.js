
var selectedId = null;

/* Per-printer device working status (only meaningful when a printer is connected). */
var STATUS_LABEL = {
	idle:'"Idle"', printing:'"Printing"', scanning:'"Scanning"',
	jam:'"Paper jam"', out_of_paper:'"Out of paper"', low_toner:'"Low toner"',
	disconnected:'"Device disconnected"', offline:'"Offline"',
	error:'"Device error"'
};
var STATUS_CLASS = {
	idle:'ps-badge-idle', printing:'ps-badge-busy', scanning:'ps-badge-busy',
	jam:'ps-badge-err', out_of_paper:'ps-badge-err', low_toner:'ps-badge-warn',
	disconnected:'ps-badge-off', offline:'ps-badge-off', error:'ps-badge-err'
};

/* System-level printer connection state (emitted by the daemon). */
var SYS_LABEL = {
	initializing:'"Initializing"',
	disconnected:'"Printer not connected"',
	detection_failed:'"Detection failed"',
	unavailable:'"Status unavailable"'
};
var SYS_CLASS = {
	initializing:'ps-badge-warn',
	disconnected:'ps-badge-off',
	detection_failed:'ps-badge-err',
	unavailable:'ps-badge-err'
};

function esc(s){
	return String(s == null ? '' : s).replace(/[&<>"]/g, function(c){
		return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c];
	});
}
function statusLabel(s){ return STATUS_LABEL[s] || esc(s); }
function statusClass(s){ return STATUS_CLASS[s] || 'ps-badge-off'; }

/* Render a system-level banner (initializing / not connected / error). */
function showSystemBanner(cls, label, msg){
	var c = SYS_CLASS[cls] || 'ps-badge-off';
	var html = '<div class="ps-card">'
		+ '<div class="ps-dev"><span class="ps-badge ' + c + '">' + esc(label) + '</span></div>'
		+ '<div class="ps-empty">' + esc(msg) + '</div></div>';
	document.getElementById('ps-device').innerHTML = html;
	document.getElementById('ps-consumables').innerHTML = '';
}

/* Hide the printer selector and consumables when no printer is connected. */
function clearPrinterUI(){
	var sel = document.getElementById('ps-printer');
	sel.innerHTML = '';
	var o = document.createElement('option');
	o.value = ''; o.text = '"(no printer)"';
	sel.appendChild(o);
	sel.disabled = true;
	document.getElementById('ps-consumables').innerHTML = '';
}

function renderDevice(printer, disconnected){
	var html = '<div class="ps-card">';
	if (disconnected || !printer) {
		html += '<div class="ps-dev"><span class="ps-badge ps-badge-off">'
		      + '"Device disconnected"' + '</span>'
		      + '<span class="ps-dev-name">"No printer detected"</span></div>';
		html += '<div class="ps-empty">"Please connect the printer via USB and wait for a status refresh."</div>';
		html += '</div>';
		document.getElementById('ps-device').innerHTML = html;
		return;
	}
	html += '<div class="ps-dev">'
	      + '<span class="ps-badge ' + statusClass(printer.device_status) + '">'
	      + statusLabel(printer.device_status) + '</span>'
	      + '<span class="ps-dev-name">' + esc(printer.model || '-')
	      + ' (' + esc(printer.usb_id || '-') + ')</span></div>';
	html += '<div class="ps-meta">"Backend": ' + esc(printer.backend || '-') + '</div>';
	var dd = window._last || {};
	var nm = (dd.ipp && dd.ipp.name) ? dd.ipp.name : '-';
	html += '<div class="ps-meta">广播名称：' + esc(nm) + '</div>';
	/* What the printer speaks decides the rendering target, so show it: when
	 * a job prints blank/garbled pages this is the first thing to check. */
	var PSTYPE = {
		xqx:   'HP 主机型 / GDI（foo2xqx 编码）',
		pcl5:  'PCL5（300 dpi）',
		pcl5e: 'PCL5e（600 dpi）',
		pcl5c: 'PCL5c 彩色',
		pcl6:  'PCL6 / PCL XL（黑白）',
		pcl6c: 'PCL6 / PCL XL（彩色）',
		ps:    'PostScript'
	};
	if (dd.printer_type) {
		html += '<div class="ps-meta">打印机类型：'
			+ esc(PSTYPE[dd.printer_type] || dd.printer_type)
			+ (dd.printer_color ? ' · 彩色' : '')
			+ (dd.resolution ? ' · ' + esc(dd.resolution) : '') + '</div>';
	}
	html += '<div class="ps-meta">' + (dd.render === 0
		? 'Ghostscript 重渲染：关闭（数据直通）'
		: 'Ghostscript 重渲染：开启') + '</div>';
	/* Parallel preprocessing only exists for the XQX target: pages are
	 * encoded on several cores while gs renders the next one. 1 means the
	 * classic single-process pipeline was chosen (config 1, or the box
	 * cannot afford more). */
	if (dd.render !== 0 && dd.workers && dd.printer_type === 'xqx') {
		html += '<div class="ps-meta">并行渲染：' + (dd.workers > 1
			? dd.workers + ' 个编码进程（多核并行）'
			: '单进程（未启用并行）') + '</div>';
	}
	html += '</div>';
	document.getElementById('ps-device').innerHTML = html;
}

function renderConsumables(printer){
	var html = '<div class="ps-card">';
	html += '<div class="ps-sub">"Consumables"</div>';
	if (printer.consumables_supported && printer.slots && printer.slots.length) {
		for (var i = 0; i < printer.slots.length; i++) {
			var s = printer.slots[i];
			var cls = (s.type == 2) ? 'ps-ink' : ((s.type == 1) ? 'ps-toner' : 'ps-other');
			var lvl = Math.max(0, Math.min(100, s.level|0));
			html += '<div class="ps-row2">'
			      + '<span class="ps-name">' + esc(s.name || '') + '</span>'
			      + '<span class="ps-bar"><span class="ps-fill ' + cls
			      + '" style="width:' + lvl + '%"></span></span>'
			      + '<span class="ps-pct">' + lvl + '%</span></div>';
		}
	} else {
		html += '<div class="ps-warn">"This printer does not support consumable level query (no consumable counting chip)"</div>';
	}
	html += '</div>';
	document.getElementById('ps-consumables').innerHTML = html;
}

function renderSoftware(sw){
	if (!sw) return;
	var html = '';

	/* Dependency checks */
	html += '<div class="ps-sub">"Dependency installation"</div>';
	html += '<ul class="ps-list">';
	var deps = sw.deps || [];
	for (var i = 0; i < deps.length; i++) {
		var d = deps[i];
		var dot = d.ok ? 'ps-dot-ok' : 'ps-dot-bad';
		var txt = d.ok ? '"Installed"' : '"Missing"';
		html += '<li><span class="ps-dot ' + dot + '"></span>'
		      + '<span class="ps-line-item">' + esc(d.label) + ' <span class="ps-meta">('
		      + esc(d.pkg) + ')</span></span>'
		      + '<span>' + txt + '</span></li>';
	}
	html += '</ul>';

	/* Service checks + controls */
	html += '<div class="ps-sub">"Services"</div>';
	html += '<ul class="ps-list">';
	var svcs = sw.services || [];
	for (var j = 0; j < svcs.length; j++) {
		var s = svcs[j];
		var sdot = s.running ? 'ps-dot-ok' : (s.enabled ? 'ps-dot-warn' : 'ps-dot-bad');
		var stxt = s.running ? '"Running"' : (s.enabled ? '"Stopped"' : '"Disabled"');
		html += '<li><span class="ps-dot ' + sdot + '"></span>'
		      + '<span class="ps-line-item">' + esc(s.label) + '</span>'
		      + '<span>' + stxt + '</span>';
		html += '<button class="ps-btn" onclick="ctrl(\'' + esc(s.name)
		      + '\',\'start\')">"Start"</button>';
		html += '<button class="ps-btn" onclick="ctrl(\'' + esc(s.name)
		      + '\',\'stop\')">"Stop"</button>';
		html += '<button class="ps-btn" onclick="ctrl(\'' + esc(s.name)
		      + '\',\'restart\')">"Restart"</button>';
		html += '<button class="ps-btn" onclick="ctrl(\'' + esc(s.name)
		      + '\',\'' + (s.enabled ? 'disable' : 'enable')
		      + '\')">' + (s.enabled ? '"Disable"' : '"Enable"') + '</button>';
		html += '</li>';
	}
	html += '</ul>';

	/* Issue diagnosis */
	html += '<div class="ps-sub">"Diagnostics"</div>';
	var issues = sw.issues || [];
	if (issues.length === 0) {
		html += '<div class="ps-issues ok">"No issues detected."</div>';
	} else {
		html += '<div class="ps-issues"><ul style="margin:0;padding-left:18px">';
		for (var k = 0; k < issues.length; k++) {
			html += '<li>' + esc(issues[k]) + '</li>';
		}
		html += '</ul></div>';
	}

	document.getElementById('ps-software').innerHTML = html;
}

function renderSelect(printers){
	var sel = document.getElementById('ps-printer');
	var had = selectedId;
	sel.innerHTML = '';
	if (!printers || printers.length === 0) {
		var o = document.createElement('option');
		o.value = ''; o.text = '"(no printer)"';
		sel.appendChild(o);
		sel.disabled = true;
		selectedId = null;
		return;
	}
	sel.disabled = (printers.length === 1);
	var found = false;
	for (var i = 0; i < printers.length; i++) {
		var p = printers[i];
		var o2 = document.createElement('option');
		o2.value = p.usb_id || ('idx' + i);
		o2.text = (p.model || '"Unknown model"') + '  [' + (p.usb_id || '?') + ']';
		sel.appendChild(o2);
		if (had && (p.usb_id === had)) found = true;
	}
	if (!found) selectedId = (printers[0].usb_id || 'idx0');
	sel.value = selectedId;
}

function onSelect(v){ selectedId = v; refreshSelected(); }

function refreshSelected(){
	if (!window._last) return;
	var printers = window._last.printers || [];
	var p = null;
	for (var i = 0; i < printers.length; i++) {
		if ((printers[i].usb_id || ('idx' + i)) === selectedId) { p = printers[i]; break; }
	}
	if (printers.length === 0) {
		renderDevice(null, true);
		document.getElementById('ps-consumables').innerHTML = '';
	} else {
		renderDevice(p, false);
		renderConsumables(p);
	}
}

/*
 * Top-level render. Decides between a system-level connection banner and the
 * per-printer device card, handling every edge case explicitly:
 *   error        -> detection failed / status file missing / refresh timeout
 *   initializing -> daemon just started, first probe not done yet
 *   disconnected -> probed OK but no printer attached (off / not connected)
 *   connected    -> show printer selector + device + consumables
 */
function render(d){
	window._last = d;
	var sw = d.software;
	renderScan(d);

	var state = d.connection_state
		|| (d.printer_count > 0 ? 'connected' : 'disconnected');

	if (state === 'error') {
		var detect = d.error && d.error.indexOf('libusb') >= 0;
		var cls = detect ? 'detection_failed' : 'unavailable';
		var lbl = detect ? SYS_LABEL.detection_failed : SYS_LABEL.unavailable;
		showSystemBanner(cls, lbl, d.error || '');
		clearPrinterUI();
		renderSoftware(sw);
		return;
	}
	if (state === 'initializing') {
		showSystemBanner('initializing', SYS_LABEL.initializing,
			'"Probing connected printers, please wait."');
		clearPrinterUI();
		renderSoftware(sw);
		return;
	}
	if (state === 'disconnected' || state === 'unknown') {
		showSystemBanner('disconnected', SYS_LABEL.disconnected,
			'"Please connect the printer via USB and turn it on, then wait for a status refresh."');
		clearPrinterUI();
		renderSoftware(sw);
		return;
	}

	/* connected: render the printer card + consumables as before */
	renderSelect(d.printers || []);
	refreshSelected();
	renderSoftware(sw);
}

/* ---------------------------------------------------------------- */
/* Test scan (SANE -> BMP). Everything is written to /tmp (tmpfs).    */
/* ---------------------------------------------------------------- */
var SCAN_START_URL = '';
var SCAN_STATE_URL = '';
var SCAN_IMAGE_URL = '';
var SCAN_CLEAN_URL = '';

var scanBuilt = false;
var scanTimer = null;

function scanMsg(text, cls){
	var el = document.getElementById('ps-scan-msg');
	if (el) {
		el.className = cls || 'ps-meta';
		el.innerHTML = text;
	}
}

function renderScan(d){
	var el = document.getElementById('ps-scan');
	if (!el || scanBuilt) return;
	var s = (d && d.scan) || {};
	if (!s.tool) {
		el.innerHTML = '<div class="ps-card"><div class="ps-warn">'
			+ '未安装扫描工具 printscan，安装后即可在此测试扫描。'
			+ '</div></div>';
		scanBuilt = true;
		return;
	}
	var html = '<div class="ps-card">';
	html += '<div class="ps-sub">测试扫描</div>';
	html += '<div class="ps-scan-row">'
		+ '<span class="ps-name">分辨率</span>'
		+ '<select id="ps-scan-dpi">'
		+ '<option value="100">100 dpi</option>'
		+ '<option value="200" selected>200 dpi</option>'
		+ '<option value="300">300 dpi</option>'
		+ '<option value="600">600 dpi</option>'
		+ '</select>'
		+ '<span class="ps-name">色彩</span>'
		+ '<select id="ps-scan-mode">'
		+ '<option value="gray" selected>灰度</option>'
		+ '<option value="color">彩色</option>'
		+ '</select>'
		+ '<button class="ps-btn" onclick="scanStart()">开始扫描</button>'
		+ '<button class="ps-btn" onclick="scanClean()">清除结果</button>'
		+ '</div>';
	html += '<div id="ps-scan-msg" class="ps-meta"></div>';
	html += '<div class="ps-preview" id="ps-scan-preview"></div>';
	html += '</div>';
	el.innerHTML = html;
	scanBuilt = true;
	scanPoll(0);
}

function scanStart(){
	var dpi = document.getElementById('ps-scan-dpi').value;
	var mode = document.getElementById('ps-scan-mode').value;
	document.getElementById('ps-scan-preview').innerHTML = '';
	scanMsg('正在启动扫描…', 'ps-busy');
	XHR.post(SCAN_START_URL, { dpi: dpi, mode: mode }, function(x, r){
		if (r && r.ok) {
			scanPoll(400);
		} else {
			scanMsg('启动扫描失败：' + esc(r ? r.error : '?'), 'ps-bad');
		}
	});
}

function scanPoll(delay){
	if (scanTimer) {
		clearTimeout(scanTimer);
	}
	scanTimer = setTimeout(function(){
		scanTimer = null;
		XHR.get(SCAN_STATE_URL, null, function(x, s){
			if (!s) return;
			if (s.status === 'running') {
				scanMsg(esc(s.message || '正在扫描…'), 'ps-busy');
				scanPoll(1000);
			} else if (s.status === 'done') {
				var url = SCAN_IMAGE_URL + '?f=' + encodeURIComponent(s.image || '')
					+ '&t=' + (new Date().getTime());
				document.getElementById('ps-scan-preview').innerHTML =
					'<img src="' + url + '" alt="scan" />';
				scanMsg('扫描完成：' + s.width + ' x ' + s.height
					+ ' @ ' + s.dpi + ' dpi, '
					+ Math.round((s.bytes || 0) / 1024) + ' KB', 'ps-ok');
			} else if (s.status === 'error') {
				scanMsg(esc(s.message || '扫描失败'), 'ps-bad');
			}
		});
	}, (delay === undefined) ? 1200 : delay);
}

function scanClean(){
	XHR.post(SCAN_CLEAN_URL, {}, function(){
		document.getElementById('ps-scan-preview').innerHTML = '';
		scanMsg('', 'ps-meta');
	});
}

function ctrl(name, action){
	var url = '';
	XHR.post(url, { service: name, action: action }, function(x, r){
		if (r && r.ok) {
			XHR.get(STATUS_URL, null, render);
		} else {
			alert('"Operation failed": ' + (r ? r.error : '?'));
		}
	});
}

var STATUS_URL = '';
XHR.poll(5, STATUS_URL, null, function(x, d){ if (d) render(d); });
