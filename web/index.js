var currentData;
var REFRESH_SECONDS = 5;
var OPERATING_MODES = {1: 'Sleep', 2: 'No LED', 3: 'Full Mode', 4: 'Cloudy', 5: 'Comma'};
var BATTERY_CHEMISTRIES = {0: 'Lead-acid', 1: 'LiFePO4'};

$(document).ready(function() {
    refreshData();
    refreshScreen();
    // Live values: only redraw while the main cards are showing, so a config form being filled
    // in is never wiped out from under the user.
    loadPumpData(showPumpCard);
    loadSensors(showSensorsIcon);
    setInterval(function() {
        showKeptCode();  // the minutes left on a kept authenticator code
        if ($('#wifi-configure').hasClass('d-none') && $('#system-info').hasClass('d-none') && $('#power-info').hasClass('d-none') && $('#relay-info').hasClass('d-none') && $('#pump-info').hasClass('d-none') && $('#sensors-info').hasClass('d-none') && $('#flow-info').hasClass('d-none')) {
            refreshData(true);
            loadPumpData(showPumpCard);
            loadSensors(showSensorsIcon);
        } else if (!$('#sensors-info').hasClass('d-none')) {
            loadSensors(showSensorsCard);
        } else if (!$('#relay-info').hasClass('d-none')) {
            refreshData(false, true);  // the relay panel's counters keep moving
        } else if (!$('#pump-info').hasClass('d-none')) {
            loadPumpData(pumpEditorRefresh);  // status and values move; the rule being edited is kept
        } else if (!$('#flow-info').hasClass('d-none')) {
            loadPumpData(function() { showFlowInfo(false); });  // live flow and the calibration count; inputs kept
        }
    }, REFRESH_SECONDS * 1000);
});

function ajaxError(data) {
    console.log("solo:" + JSON.stringify(data));
    alert("There was an error processing your request:" + JSON.stringify(data));
    return false;
}

//
// wifi functions
//
$(document).on('click', '#wifi-switch', function() {
    if ($("#wifi-switch").is(':checked')) {
        setStationMode();
    } else {
        setAccessPointMode();
    }
});

function setAccessPointMode() {
    $('#wifi-switch').prop('checked', false);
    $('.ap-mode').removeClass('d-none').addClass('d-block');
    $('.station-mode').removeClass('d-block').addClass('d-none');
    $('#ap-address').val(currentData.soft_ap_ssid);
    $('#ap-password').val('');
    $('#ap-hostname').val(currentData.hostname);
}

function setStationMode() {
    var ssids = [];
    try {
        ssids = JSON.parse(currentData.ssids);
    } catch (e) {
        ssids = [];
    }
    $('.station-mode').removeClass('d-none').addClass('d-block');
    $('.ap-mode').removeClass('d-block').addClass('d-none');
    $('#ssid').find('option').remove().end();
    $('#wifi-switch').prop('checked', true);
    $.each(ssids, function(i, ss) {
        var optionText = ss.ssid + '   ' + ss.rssi + '  ' + (ss.enc ? 'pwd' : '');
        $('#ssid').append($("<option>", {
            value: ss.ssid,
            text: optionText
        }));
    });
    if (currentData.ssid != '') {
        $('#ssid').val(currentData.ssid);
    }
    $('#wifi-password').val('');
    $('#hostname').val(currentData.hostname);
}

$(document).on('click', '#wifi-config-icon', function() {
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#wifi-configure').removeClass('d-none').addClass('d-block');
    if (currentData.stationmode) {
        setStationMode();
    } else {
        setAccessPointMode();
    }
});

// WiFi at night (Gloria's /GloriaServlet, GetWifiNight / SetWifiNight) - saved as soon as it's flipped
function loadWifiNight() {
    $('#wifi-night-status').text('');
    $.ajax({
        type: 'GET', url: '/GloriaServlet', data: {formName: 'GetWifiNight'}, dataType: 'json',
        success: function(d) { if (d) $('#wifi-night-switch').prop('checked', !!d.on); }
    });
}
$(document).on('click', '#wifi-config-icon', loadWifiNight);

$(document).on('change', '#wifi-night-switch', function() {
    var on = $(this).is(':checked');
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetWifiNight', on: on ? 1 : 0},
        success: function() { $('#wifi-night-status').text(on ? 'Saved: WiFi stays on at night' : 'Saved: WiFi off at night'); },
        error: function(x, t, e) { $('#wifi-night-switch').prop('checked', !on); ajaxError(x, t, e); }
    });
});

$(document).on('click', '#wifi-configure-cancel', function() {
    refreshScreen();
});

$(document).on('click', '#wifi-configure-submit', function() {
    if ($("#wifi-switch").is(':checked')) {
        var ssid = $('#ssid').val();
        var pass = $('#wifi-password').val();
        var host = $('#hostname').val();
        if (ssid == undefined || ssid == '') {
            alert("Please input SSID");
            return false;
        }
        if (host == undefined || host == '') {
            alert("Please input Host");
            return false;
        }
        $.ajax({
            type: "POST",
            url: "/LangleyServlet",
            data: {formName: 'ConfigSTA', ssid: ssid, pass: pass, host: host},
            success: function(result) {
                currentData = JSON.parse(result);
                refreshScreen();
            },
            error: ajaxError
        });
    } else {
        var apaddress = $('#ap-address').val();
        var apPass = $('#ap-password').val();
        var apHost = $('#ap-hostname').val();
        if (apaddress == undefined || apaddress == '') {
            alert("Please input AP Address");
            return false;
        }
        if (apHost == undefined || apHost == '') {
            alert("Please input Host");
            return false;
        }
        $.ajax({
            type: "POST",
            url: "/LangleyServlet",
            data: {formName: 'ConfigAP', apaddress: apaddress, pass: apPass, host: apHost},
            success: function(result) {
                currentData = JSON.parse(result);
                refreshScreen();
            },
            error: ajaxError
        });
    }
    alert("Please wait 5 seconds and refresh");
});

//
// system info, time and GPS
//
$(document).on('click', '#system-info-icon', function() {
    $('.display-module').removeClass('d-block').addClass('d-none');
    if ($('#system-info').hasClass('d-block')) {
        $('#system-info').removeClass('d-block').addClass('d-none');
    } else {
        $('#system-info').removeClass('d-none').addClass('d-block');
    }
    if (currentData.internetAvailable) {
        $('#internet-time-configure-button').removeClass('d-none').addClass('d-block');
        $('#internet-ping-time').html(currentData.internetPingTime);
    } else {
        $('#internet-time-configure-button').removeClass('d-block').addClass('d-none');
        $('#internet-ping-time').html('');
    }
    $('#latitude').val(currentData.latitude == null ? '' : currentData.latitude);
    $('#longitude').val(currentData.longitude == null ? '' : currentData.longitude);
});

// OLED screen rotation time (Gloria's /GloriaServlet, GetDisplay / SetDisplay)
$(document).on('click', '#system-info-icon', function() {
    $('#screen-seconds-status').text('');
    $.ajax({
        type: 'GET', url: '/GloriaServlet', data: {formName: 'GetDisplay'}, dataType: 'json',
        success: function(d) { if (d && d.screenSec) $('#screen-seconds').val(d.screenSec); }
    });
    $('#sample-minutes-status').text('');
    $.ajax({
        type: 'GET', url: '/GloriaServlet', data: {formName: 'GetSampleTime'}, dataType: 'json',
        success: function(d) { if (d && d.minutes) $('#sample-minutes').val(d.minutes); }
    });
});

// How often the RS485 sensors go to Annabelle
$(document).on('click', '#save-sample-minutes-button', function() {
    var v = Number($('#sample-minutes').val());
    if (!Number.isInteger(v) || v < 1 || v > 60) { alert('Enter whole minutes from 1 to 60'); return; }
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetSampleTime', minutes: v},
        success: function() { $('#sample-minutes-status').text('Saved: every ' + v + (v === 1 ? ' minute' : ' minutes')); },
        error: ajaxError
    });
});

$(document).on('click', '#save-screen-seconds-button', function() {
    var v = parseInt($('#screen-seconds').val(), 10);
    if (isNaN(v) || v < 1 || v > 60) { alert('Enter whole seconds from 1 to 60'); return; }
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetDisplay', screenSec: v},
        success: function() { $('#screen-seconds-status').text('Saved: ' + v + ' s per screen'); },
        error: ajaxError
    });
});

$(document).on('click', '#system-info-cancel', function() {
    refreshScreen();
});

$(document).on('click', '#manual-time-button', function() {
    var date = new Date();
    var day = ("0" + date.getDate()).slice(-2);
    var month = ("0" + (date.getMonth() + 1)).slice(-2);
    var today = date.getFullYear() + "-" + month + "-" + day + 'T' + ("0" + date.getHours()).slice(-2) + ":" + ("0" + date.getMinutes()).slice(-2) + ":" + ("0" + date.getSeconds()).slice(-2);
    $('#date-input').val(today);
    $('#manual-time-modal').modal('show');
});

$(document).on('click', '#manual-time-submit', function() {
    var date = new Date($('#date-input').val());
    if (date.getTime() < 10000) {
        alert('Please input valid time');
        return false;
    }
    var year = date.getFullYear() - 2000;
    var time = "SetTime#" + date.getDate() + "#" + (date.getMonth() + 1) + "#" + year + "#" + date.getDay() + "#" + date.getHours() + "#" + date.getMinutes() + "#" + date.getSeconds();
    $.ajax({
        type: "POST",
        url: "/LangleyServlet",
        data: {formName: "ManualSetTime", time: time},
        success: function(result) {
            $('#manual-time-modal').modal('hide');
            currentData = JSON.parse(result);
            refreshScreen();
        },
        error: ajaxError
    });
});

$(document).on('click', '#internet-time-configure-button', function() {
    $.ajax({
        type: "POST",
        url: "/LangleyServlet",
        data: {formName: "SetTimeViaInternet"},
        success: function(result) {
            currentData = JSON.parse(result);
            refreshScreen();
        },
        error: ajaxError
    });
});

//
// GPS: the Latitude/Longitude fields take decimal degrees (-33.859722) or degrees minutes
// seconds as the iPhone Compass shows them (33°51′35″ S), or typed with spaces (33 51 35 S).
// S and W (or a minus sign) make it negative. Converted to decimal before it is saved.
//
function parseCoordinate(text, positiveLetter, negativeLetter, max) {
    var s = String(text).trim().toUpperCase();
    if (s == '') return null;
    var sign = 1;
    var m = s.match(/^([NSEW])\s*(.*)$/) || s.match(/^(.*?)\s*([NSEW])$/);
    if (m) {
        var letter = /^[NSEW]$/.test(m[1]) ? m[1] : m[2];
        s = /^[NSEW]$/.test(m[1]) ? m[2] : m[1];
        if (letter == negativeLetter) sign = -1;
        else if (letter != positiveLetter) return null;
    }
    if (s.charAt(0) == '-') {
        sign = -1;
        s = s.substring(1);
    }
    var parts = s.split(/[\s°º˚′'’″"]+/).filter(function(p) { return p != ''; });
    if (parts.length < 1 || parts.length > 3) return null;
    for (var i = 0; i < parts.length; i++) {
        if (!/^\d+(\.\d+)?$/.test(parts[i])) return null;
    }
    var deg = parseFloat(parts[0]);
    var min = parts.length > 1 ? parseFloat(parts[1]) : 0;
    var sec = parts.length > 2 ? parseFloat(parts[2]) : 0;
    if (min >= 60 || sec >= 60) return null;
    var value = deg + min / 60 + sec / 3600;
    if (value > max) return null;
    return Math.round(sign * value * 1000000) / 1000000;
}

function showCoordinatePreview(field, positiveLetter, negativeLetter, max) {
    var text = $('#' + field).val();
    var value = parseCoordinate(text, positiveLetter, negativeLetter, max);
    var preview = $('#' + field + '-preview');
    if (String(text).trim() == '') preview.css('color', '').text('');
    else if (value == null) preview.css('color', '#c0392b').text('Not understood');
    else preview.css('color', '#198754').text('= ' + value);
}

$(document).on('input', '#latitude', function() { showCoordinatePreview('latitude', 'N', 'S', 90); });
$(document).on('input', '#longitude', function() { showCoordinatePreview('longitude', 'E', 'W', 180); });

$(document).on('click', '#save-gps-button', function() {
    var latText = $('#latitude').val();
    var longText = $('#longitude').val();
    if (latText.trim() == '') {
        alert("Please input the latitude");
        return false;
    }
    if (longText.trim() == '') {
        alert("Please input the longitude");
        return false;
    }
    var lat = parseCoordinate(latText, 'N', 'S', 90);
    var long = parseCoordinate(longText, 'E', 'W', 180);
    if (lat == null) {
        alert("The latitude is not understood. Use decimal (-33.859722) or degrees minutes seconds (33 51 35 S).");
        return false;
    }
    if (long == null) {
        alert("The longitude is not understood. Use decimal (151.211111) or degrees minutes seconds (151 12 40 E).");
        return false;
    }
    $.ajax({
        type: "POST",
        url: "/LangleyServlet",
        data: {formName: "SetGPS", lat: lat, long: long},
        success: function(result) {
            currentData = JSON.parse(result);
            refreshScreen();
        },
        error: ajaxError
    });
});

//
// raw data (tap the device name)
//
$(document).on('click', '.show-raw-data', function() {
    var tabledata = '<table class="table table-striped">';
    for (const key in currentData) {
        if (key != 'ssids') {
            tabledata += '<tr><td>' + key + '</td><td>' + currentData[key] + '</td></tr>';
        } else {
            var ssids = [];
            try {
                ssids = JSON.parse(currentData[key]);
            } catch (e) {
                ssids = [];
            }
            tabledata += '<tr><td>' + key + '</td><td>';
            for (let i = 0; i < ssids.length; i++) {
                let s = ssids[i];
                var icon = s.secure == 0 ? '' : '<i class="fa fa-lock"></i>';
                tabledata += s.ssid + " rssi=" + s.rssi + " ch=" + s.channel + " " + icon + '<br>';
            }
            tabledata += '</td></tr>';
        }
    }
    tabledata += '</table>';
    $('#raw-data-table').empty().append(tabledata);
    $('#raw-data-title').html(currentData.devicename);
    $('#raw-data-json').empty().append('<code>' + JSON.stringify(currentData) + '</code>');
    $('#show-raw-data-modal').modal('show');
});

//
// data
//
function refreshData(redraw, relayOnly) {
    $.ajax({
        type: "GET",
        async: !!redraw || !!relayOnly,
        url: "/LangleyServlet",
        data: {formName: "GetWebData"},
        success: function(result) {
            currentData = JSON.parse(result);
            if (redraw) refreshScreen();
            showRelayIcon();
            if (relayOnly) showRelayInfo();
        },
        error: function(data) {
            // A live refresh failing (device asleep, WiFi dropped) is expected - only the first,
            // page-load request is worth an alert.
            console.log("solo:" + JSON.stringify(data));
            if (!redraw && !relayOnly) alert("There was an error processing your request:" + JSON.stringify(data));
        }
    });
}

function show(id) {
    $('#' + id).removeClass('d-none').addClass('d-block');
}

function fixed(value, digits) {
    var n = Number(value);
    return isNaN(n) ? '-' : n.toFixed(digits);
}

function showRuntime(hours) {
    if (!hours || hours <= 0) return 'runtime: n/a';
    if (hours >= 48) return 'runtime: ' + (hours / 24).toFixed(1) + ' days';
    return 'runtime: ' + hours.toFixed(1) + ' h';
}

function showBattery() {
    $('#langley-battery-value').html(fixed(currentData.batteryVoltage, 2));
    var mA = Number(currentData.batteryCurrentMa);
    var flow = mA >= 0 ? 'charging ' + mA.toFixed(0) + ' mA' : 'discharging ' + (-mA).toFixed(0) + ' mA';
    var chemistry = BATTERY_CHEMISTRIES[currentData.batteryChemistry] || '';
    var st = pumpData && pumpData.status;
    var tc = st && st.batteryTempC;  // the thermistor, from GetPumpData
    var temp = typeof tc === 'number' ? ' &middot; ' + (st.batteryHot ? '<b style="color:#c62828">' + tc.toFixed(1) + ' &deg;C TOO HOT</b>' : tc.toFixed(1) + ' &deg;C') : '';
    $('#langley-battery-detail').html(flow + temp + '<br>' + chemistry + ', ' + showRuntime(currentData.estimatedRuntime));
    show('langley-battery');
}

function showSolar() {
    $('#langley-solar-value').html(fixed(currentData.solarVoltage, 1));
    $('#langley-solar-detail').html(fixed(currentData.solarCurrentMa, 0) + ' mA');
    show('langley-solar');
}

function showMode() {
    $('#langley-mode-value').html(OPERATING_MODES[currentData.operatingStatus] || '-');
    $('#langley-mode-detail').html('overnight use: ' + fixed(currentData.overnightMah, 0) + ' mAh');
    show('langley-mode');
}

function refreshScreen() {
    $('.display-module').removeClass('d-block').addClass('d-none');

    $('#host-name').html(currentData.devicename);
    $('#ssid-name').html(currentData.ssid);
    var d = new Date(currentData.secondsTime * 1000);
    var minutes = String(d.getMinutes()).padStart(2, '0');
    var seconds = String(d.getSeconds()).padStart(2, '0');
    $('#time').html(d.getHours() + ":" + minutes + ":" + seconds + " " + d.getDate() + "/" + (d.getMonth() + 1) + "/" + d.getFullYear());

    $('#lora-logo').css('color', currentData.lora ? 'blue' : 'red');

    $('#serial-number').html(currentData.serialnumber);
    $('#temperature').html(currentData.temperature + '&#8451;');
    $("#rtc-bat-volt").html(fixed(currentData.rtcBatVolt, 2));
    if (currentData.rtcBatVolt >= 2.7) {
        $('#rtc-battery-icon').css("color", "green");
    } else if (currentData.rtcBatVolt >= 2.5) {
        $('#rtc-battery-icon').css("color", "yellow");
    } else {
        $('#rtc-battery-icon').css("color", "red");
    }

    show('wifi-info');
    showPumpCard();
    showBattery();
    showSolar();
    showMode();
    showSoilCards();  // soil probes and the RS485 main-screen cards, straight away (not at the next refresh)
}

// ---- Power panel (the bolt under the cog) - same layout as Daffodil's, with the Valentino Build 3
// charger, thermistor and coin cell. Data from /LangleyServlet?formName=GetPowerData every 5 s.
var powerTimer = null;
var RESET_REASONS = {0: 'Unknown', 1: 'Power on', 2: 'External pin', 3: 'Software', 4: 'Crash', 5: 'Interrupt watchdog',
    6: 'Task watchdog', 7: 'Watchdog', 8: 'Deep sleep', 9: 'Brownout', 10: 'SDIO'};
var CHARGER_STATES = {0: 'unknown', 1: 'no input power', 2: 'charging', 3: 'charge complete', 4: 'suspended / fault / no battery', 5: 'invalid STAT levels'};
// Charge stage from the firmware (battery voltage and current while charging). Lead-acid: bulk ->
// absorption -> float. LiFePO4: constant current -> constant voltage -> complete.
var LEAD_ACID_STAGES = {1: 'bulk', 2: 'absorption', 3: 'float (full)', 4: 'complete'};
var LIFEPO4_STAGES = {1: 'constant current', 2: 'constant voltage', 3: 'constant voltage', 4: 'complete'};

function chargerText(d, live){
    var state = CHARGER_STATES[live.chargerState] || '-';
    var stages = d.chemistry == 1 ? LIFEPO4_STAGES : LEAD_ACID_STAGES;
    if(live.chargerState == 2 && stages[live.chargeStage]) return 'charging: ' + stages[live.chargeStage];
    return state;
}

function pwRow(label, value){
    return '<div class="pw-row"><span>' + label + '</span><span>' + value + '</span></div>';
}

function pwDuration(sec){
    sec = Math.round(sec);
    if(sec < 60) return sec + ' s';
    if(sec < 3600) return Math.floor(sec / 60) + ' min';
    if(sec < 86400) return Math.floor(sec / 3600) + ' h ' + Math.floor((sec % 3600) / 60) + ' min';
    return Math.floor(sec / 86400) + ' d ' + Math.floor((sec % 86400) / 3600) + ' h';
}

// Langley's battery current is positive while charging
function pwCurrent(ma){
    var a = Math.abs(ma).toFixed(0) + ' mA';
    if(Math.abs(ma) < 5) return a;
    return a + (ma > 0 ? ' charging' : ' out');
}

function showPowerInfo(d){
    var live = d.live || {};
    var batteryV = live.batteryV || 0;
    var soc = Math.round(live.socPercent >= 0 ? live.socPercent : 0);
    var color = soc >= 50 ? '#2e7d32' : soc >= 20 ? '#f9c74f' : '#c62828';
    $('#pw-battery-fill').css({width: '100%', background: color});
    $('#pw-battery-text').text(batteryV > 1 ? soc + ' %' : 'no battery').css('color', soc >= 20 && soc < 50 ? '#000' : '#fff');
    // While charging the charger lifts the terminal voltage, so the state of charge reads high
    var floating = live.chargeStage == 3;
    var charging = live.batteryMa > 5 && !floating;
    $('#pw-battery-fill').css('opacity', charging ? 0.45 : 1);
    if(charging) $('#pw-battery-text').text(soc + ' %*').css('color', '#000');
    // Float: the charge current has tapered to a trickle at the set voltage, so the battery is full
    if(floating) $('#pw-battery-fill').css('background', '#2e7d32'), $('#pw-battery-text').text('Full').css('color', '#fff');
    $('#pw-soc-note').html(batteryV <= 1 ? '' : floating
        ? 'Float: held at ' + (live.chargeVolts || 0).toFixed(1) + ' V, ' + Math.max(0, live.batteryMa).toFixed(0) + ' mA trickle'
        : charging
        ? '<span style="color:#ef6c00">* Charging (' + ((d.chemistry == 1 ? LIFEPO4_STAGES : LEAD_ACID_STAGES)[live.chargeStage] || 'charging') + ') - the voltage reads high, so this is too high. It settles 10-30 min after charging stops.</span>'
        : 'about ' + Math.round(soc / 100 * d.capacityMah) + ' of ' + d.capacityMah + ' mAh &middot; ' + (BATTERY_CHEMISTRIES[d.chemistry] || '') + ' &middot; estimated from ' + batteryV.toFixed(2) + ' V');

    var html = '';
    html += pwRow('Battery', batteryV.toFixed(2) + ' V');
    html += pwRow('Battery current', pwCurrent(live.batteryMa || 0));
    html += pwRow('Solar panel', (live.panelV || 0).toFixed(2) + ' V');
    html += pwRow('Solar panel current', Math.max(0, live.panelMa || 0).toFixed(0) + ' mA');
    html += pwRow('Charger', chargerText(d, live));
    html += pwRow('Charge voltage (JP7/JP8)', (live.chargeVolts || 0).toFixed(1) + ' V' + (live.chargeVoltsSet ? '' : ' (by chemistry)'));
    if (!powerChargeFilled && live.chargeVoltsSet !== undefined) {  // once per opening, so a choice being made is not undone
        $('#charge-volts').val(String(live.chargeVoltsSet ? Number(live.chargeVoltsSet).toFixed(1) : 0));
        powerChargeFilled = true;
    }
    html += pwRow('Battery temperature', live.batteryTempC !== undefined ? live.batteryTempC.toFixed(1) + ' &deg;C' : 'no thermistor');
    html += pwRow('Mode', OPERATING_MODES[live.operatingStatus] || ('Mode ' + live.operatingStatus));
    html += pwRow('Pump relay output', live.pumpRelay ? 'on' : 'off');
    html += pwRow('Main switch SW1', live.emergencyClosed ? 'on' : 'OFF');
    html += pwRow('Awake for', pwDuration(d.uptimeSec));
    $('#pw-sensors').html(html);

    html = '';
    html += pwRow('Chemistry (JP3)', BATTERY_CHEMISTRIES[d.chemistry] || '-');
    html += pwRow('STAT1 / STAT2', (live.stat1V || 0).toFixed(2) + ' V / ' + (live.stat2V || 0).toFixed(2) + ' V');
    html += pwRow('Board temperature', (live.boardTempC || 0).toFixed(1) + ' &deg;C');
    html += pwRow('RTC coin cell', live.rtcBatV > 0 ? live.rtcBatV.toFixed(2) + ' V' : 'not read');
    $('#pw-board').html(html);

    var v = d.vital;
    if(!v){
        $('#pw-vital').html('<div style="font-size:14px;color:#6c757d">Not built yet this boot - the first report goes out with the next LoRa send.</div>');
        return;
    }
    html = '';
    html += pwRow('Report built', pwDuration(v.ageSec) + ' ago (#' + v.seq + ')');
    html += pwRow('Resets', v.resetCount + ' - last ' + (RESET_REASONS[v.lastResetReason] || v.lastResetReason)
        + (v.lastResetAgoSec ? ', ' + pwDuration(v.lastResetAgoSec) + ' ago' : ''));
    html += pwRow('Wakes', v.wakeCount + (v.earlyWakeCount ? ' (' + v.earlyWakeCount + ' early)' : '') + (v.commaWakeCount ? ', ' + v.commaWakeCount + ' comma' : ''));
    html += pwRow('Awake / asleep', pwDuration(v.awakeSec) + ' / ' + pwDuration(v.sleptSec));
    html += pwRow('Wake voltage', v.wakeV ? v.wakeV.toFixed(2) + ' V' : '-');
    html += pwRow('Lowest voltage', v.minV ? v.minV.toFixed(2) + ' V' : '-');
    html += pwRow('Charge in', v.chargeInMah.toFixed(1) + ' mAh');
    html += pwRow('Charge out', v.dischargeOutMah.toFixed(1) + ' mAh');
    html += pwRow('Panel energy', v.panelInWh.toFixed(2) + ' Wh');
    html += pwRow('Last LoRa send', v.txMs + ' ms, peak ' + v.txPeakMa + ' mA' + (v.txMinV ? ', dip ' + v.txMinV.toFixed(2) + ' V' : ''));
    html += pwRow('LoRa failures', v.loraTxFails);
    html += pwRow('Firmware', v.firmwareBuild);
    $('#pw-vital').html(html);
}

// ---- Battery over-temperature alarm (2026-12-10): GetPumpData status batteryTempC, batteryAlarmC (0 = off), batteryHot.
// The banner shows on every screen; the threshold is set in the power panel (POST SetBatteryAlarm temp).
function showBatteryHotBanner() {
    var st = pumpData && pumpData.status;
    var b = $('#battery-hot-banner');
    if (!st || !st.batteryHot) { b.hide(); return; }
    b.text('BATTERY TOO HOT: ' + fixed(st.batteryTempC, 1) + ' \u00B0C, at or above its alarm of ' + fixed(st.batteryAlarmC, 1)
        + ' \u00B0C. Check the battery, the charger and the shed ventilation.').show();
}

function fillBatteryAlarm() {
    var st = pumpData && pumpData.status;
    if (st && st.batteryAlarmC !== undefined) $('#bat-alarm-c').val(st.batteryAlarmC);
}

$(document).on('click', '#bat-alarm-save', function() {
    var btn = $(this).prop('disabled', true);
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetBatteryAlarm', temp: $('#bat-alarm-c').val()},
        success: function() {
            var v = Number($('#bat-alarm-c').val());
            toast(v === 0 ? 'Battery temperature alarm off' : 'Battery alarm set to ' + v + ' \u00B0C');
            setTimeout(function() { loadPumpData(function() { fillBatteryAlarm(); btn.prop('disabled', false); }); }, 1500);
        },
        error: function(x) { toast(x.responseText || 'Failed', true); btn.prop('disabled', false); }
    });
});

var powerChargeFilled = false;
$(document).on('click', '#charge-volts-save', function() {
    var btn = $(this).prop('disabled', true), v = $('#charge-volts').val();
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetChargeVolts', v: v},
        success: function() { toast(v === '0' ? 'Charge voltage: by chemistry' : 'Charge voltage set to ' + v + ' V'); btn.prop('disabled', false); setTimeout(loadPowerInfo, 1500); },
        error: function(x) { toast(x.responseText || 'Failed', true); btn.prop('disabled', false); }
    });
});

function loadPowerInfo(){
    $.ajax({
        type: "GET",
        url: "/LangleyServlet",
        data: {formName: "GetPowerData"},
        success: function(result){ showPowerInfo(JSON.parse(result)); },
        error: function(){ $('#pw-sensors').html('<div style="color:#c62828">Cannot reach the Langley</div>'); }
    });
}

function stopPowerInfo(){
    if(powerTimer){ clearInterval(powerTimer); powerTimer = null; }
}

$(document).on('click', '#power-info-icon', function(){
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#power-info').removeClass('d-none').addClass('d-block');
    loadPumpData(fillBatteryAlarm);
    powerChargeFilled = false;
    loadPowerInfo();
    stopPowerInfo();
    powerTimer = setInterval(loadPowerInfo, 5000);
});

$(document).on('click', '#power-info-close', function(){
    stopPowerInfo();
    refreshScreen();
});

$(document).on('click', '#system-info-icon', function(){
    stopPowerInfo();
});

// ---- Relay panel (2026-11-11) - the R under the bolt. currentData.relay comes with GetWebData:
// {on, strongDbm, heard, sent, strong, dup, dropped, last, lastAction, lastRssi, lastAgeSec}.
// The R is green while relaying, grey when off.
function showRelayIcon() {
    var r = currentData && currentData.relay;
    $('#relay-icon-letter').css('color', r && r.on ? '#2e7d32' : '#6c757d');
}

function showRelayInfo() {
    var r = currentData && currentData.relay;
    if (!r) { $('#relay-status').html('This firmware has no relay'); return; }
    $('#relay-switch').prop('checked', !!r.on);
    if (!$('#relay-strong').data('touched')) $('#relay-strong').val(String(r.strongDbm));
    if (!$('#relay-minv').is(':focus') && r.minVolts !== undefined) $('#relay-minv').val(Number(r.minVolts).toFixed(1));
    if (r.minVolts !== undefined) {
        // Gloria never sleeps except on a critically low battery (2026-11-25), so the min-volts limit no longer decides anything
        $('#relay-awake').html(!r.on ? ''
            : r.keepingAwake ? '&#9790; Awake and relaying with the LEDs and display off - battery ' + fixed(r.battery, 2) + ' V'
            : '');
    }
    $('#relay-status').html(r.on
        ? '<b style="color:#2e7d32">ON</b> &middot; ' + r.sent + ' relayed, ' + r.strong + ' not relayed (strong), ' + r.dup + ' already relayed'
            + (r.dropped ? ', ' + r.dropped + ' dropped' : '')
        : '<b style="color:#6c757d">OFF</b>');
    var t = '';
    if (r.on && r.last !== undefined && r.lastAgeSec < 60) {
        var ago = r.lastAgeSec < 2 ? 'just now' : r.lastAgeSec + ' s ago';
        t = r.lastAction === 'strong'
            ? '&#8856; <b>' + r.last + '</b> received but not relayed - strong signal (' + r.lastRssi + ' dBm) &middot; ' + ago
            : '&#8594; <b>' + r.last + '</b> relayed ' + ago;
    }
    $('#relay-ticker').html(t);
}

function setRelay() {
    $.ajax({
        type: "POST",
        url: "/LangleyServlet",
        data: {formName: "SetRelay", on: $('#relay-switch').is(':checked') ? 1 : 0, dbm: $('#relay-strong').val(), minv: $('#relay-minv').val()},
        success: function(result) {
            $('#relay-strong').data('touched', false);
            // applied on Langley's next loop pass - read it back shortly
            setTimeout(function() { refreshData(false, true); }, 1500);
        },
        error: ajaxError
    });
}

$(document).on('click', '#relay-info-icon', function() {
    if (typeof stopPowerInfo === 'function') stopPowerInfo();
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#relay-info').removeClass('d-none').addClass('d-block');
    showRelayInfo();
    refreshData(false, true);
});
$(document).on('change', '#relay-switch', setRelay);
$(document).on('click', '#relay-minv-save', function() {
    var v = parseFloat($('#relay-minv').val());
    if (isNaN(v) || v < 9 || v > 15) { alert('Enter a voltage between 9 and 15'); return; }
    setRelay();
});
$(document).on('change', '#relay-strong', function() { $(this).data('touched', true); setRelay(); });
$(document).on('click', '#relay-info-close', function() { refreshScreen(); });

// ---- Pump (2026-11-18) - the Pump and Flow cards, and the rule editor (the P under the R). Data from
// /GloriaServlet?formName=GetPumpData: {status, rule, types:[{id,name,fields:[{id,label,units}]}],
// devices:[{t,name,age,rssi,stale,values:{field: value|null}}]}. The rows look like the colour rules of the
// devices.digitalstables.com tab editor: device, variable, comparison, value. Device names arrive over the
// radio, so everything here is set as text, never as HTML.
var pumpData = null;
var pumpEdit = null;  // the rule being edited - a copy, kept while the status refreshes
var PUMP_OPS = [['<', 'below'], ['<=', 'at or below'], ['>', 'above'], ['>=', 'at or above']];
var PUMP_OP_SYMBOL = {'<': '<', '<=': '≤', '>': '>', '>=': '≥'};

function loadPumpData(then) {
    $.ajax({
        type: 'GET', url: '/GloriaServlet', data: {formName: 'GetPumpData'}, dataType: 'json',
        success: function(d) { pumpData = d; showPumpIcon(); showBatteryHotBanner(); if (then) then(); },
        error: function(e) { console.log('pump: ' + JSON.stringify(e)); }
    });
}

function pumpType(id) { return (pumpData && pumpData.types || []).find(function(t) { return t.id === id; }); }
function pumpField(typeId, fieldId) { var t = pumpType(typeId); return t ? t.fields.find(function(f) { return f.id === fieldId; }) : null; }
function pumpDevice(typeId, name) { return (pumpData && pumpData.devices || []).find(function(d) { return d.t === typeId && d.name === name; }); }
function pumpAge(s) { return s < 90 ? s + ' s' : s < 5400 ? Math.round(s / 60) + ' min' : (s / 3600).toFixed(1) + ' h'; }
function pumpFieldText(f) { return f ? f.label + ' (' + f.units + ')' : '?'; }

// The condition's value now, and whether it holds: {text, holds (true/false/null = no data)}
function pumpConditionNow(c) {
    var d = pumpDevice(c.t, c.d);
    if (!d) return {text: 'not heard', holds: null};
    if (d.stale) return {text: 'stale - last heard ' + pumpAge(d.age) + ' ago', holds: null};
    var v = d.values[c.f];
    if (v === null || v === undefined) return {text: 'no reading', holds: null};
    var f = pumpField(c.t, c.f);
    var holds = c.op === '<' ? v < c.v : c.op === '<=' ? v <= c.v : c.op === '>' ? v > c.v : v >= c.v;
    return {text: 'now ' + Number(v).toFixed(1) + ' ' + (f ? f.units : ''), holds: holds};
}

function showPumpIcon() {
    var st = pumpData && pumpData.status;
    var color = !st ? '#6c757d' : st.fault ? '#c62828' : st.stale ? '#d4a000' : st.pump ? '#2e7d32' : '#6c757d';
    $('#pump-icon-letter').css('color', color);
}

function pumpStatusText(st) {
    var t = (st.auto ? 'AUTO' : 'MANUAL') + ' · pump ' + (st.pump ? 'ON' : 'off') + ' (' + st.reason + ')';
    if (st.pump) t += ' for ' + pumpAge(st.onSec);
    return t;
}

// A Gloria without a pump or without a flow meter of its own (2027-01-01): switches in Settings (the cog)
function showFitted(id, fitted) {
    if (fitted) show(id);
    else $('#' + id).removeClass('d-block').addClass('d-none');
}

function loadFitted() {
    loadSensors(function() {
        $('#has-pump').prop('checked', mainCfg('pump', true).show);
        $('#has-flow').prop('checked', mainCfg('flow', true).show);
    });
}
$(document).on('click', '#system-info-icon', function() { $('#fitted-status').text(''); loadFitted(); });
$(document).on('change', '#has-pump, #has-flow', function() {
    var pump = this.id === 'has-pump', on = $(this).is(':checked');
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetMainCard', key: pump ? 'pump' : 'flow', show: on ? 1 : 0},
        success: function() { $('#fitted-status').css('color', '').text('Saved: ' + (pump ? 'pump ' : 'flow meter ') + (on ? 'shown' : 'hidden')); loadFitted(); },
        error: function(x) { $('#fitted-status').css('color', '#c62828').text(x.responseText || 'Failed'); loadFitted(); }
    });
});

function showPumpCard() {
    if (!pumpData) return;
    var st = pumpData.status;
    $('#gloria-pump-value').text(st.pump ? 'ON' : 'off').css('color', st.fault ? '#c62828' : st.pump ? '#2e7d32' : '');
    $('#gloria-pump-mode').text(st.auto ? 'AUTO' : 'MANUAL');
    var detail = st.fault ? 'stopped: no flow - press START or clear it in the rule (P)'
        : st.stale ? 'data stale - the rule cannot be worked out' : st.reason;
    if (st.sunLow && !st.fault) detail += ' (sun ' + st.sunPct + ' %)';
    if (st.sw1 === 'open') detail += ' · main switch OFF';
    $('#gloria-pump-detail').text(detail);
    showFitted('gloria-pump', mainCfg('pump', true).show);
    $('#pump-info-icon').toggle(mainCfg('pump', true).show);
    showLeds(st);
    $('#gloria-flow-value').text(fixed(st.flow, 1));
    $('#gloria-flow-detail').html('&nbsp;');
    var fc = mainCfg('flow', true);
    $('#gloria-flow-title').text(fc.name || 'Flow');
    $('#gloria-volume-title').text((fc.name || 'Flow') + ' Volume');
    $('#gloria-volume-value').text(flowTotalText(st.total));
    $('#gloria-volume-detail').text(flowSinceText(st.totalSince));
    showFitted('gloria-flow', fc.show);
    showFitted('gloria-volume', fc.show);
    showRuleCards();
    if (currentData) showBattery();  // the battery temperature arrives with the pump data
}

// ---- Main-screen cards for the pump rule (2026-12-15, Ari): one card per value the rule looks at (device + field),
// its value now, and under it each start / stop condition on it and whether it holds - the "now 92.9 % - holds"
// of the rule editor, without opening P. Rebuilt with each GetPumpData; hidden while a panel is open.
function showRuleCards() {
    var rule = pumpData && pumpData.rule;
    if (!rule) return;
    var mainShowing = !$('#wifi-info').hasClass('d-none');
    var groups = [], byKey = {};
    ['start', 'stop'].forEach(function(list) {
        (rule[list] || []).forEach(function(c) {
            var key = c.t + '|' + c.d + '|' + c.f;
            if (!byKey[key]) { byKey[key] = {c: c, conds: []}; groups.push(byKey[key]); }
            byKey[key].conds.push({list: list, c: c});
        });
    });
    var html = groups.map(function(g) {
        var c = g.c, f = pumpField(c.t, c.f), d = pumpDevice(c.t, c.d);
        var v = d && !d.stale ? d.values[c.f] : null;
        var has = v !== null && v !== undefined;
        var problem = !d ? 'not heard' : d.stale ? 'stale - last heard ' + pumpAge(d.age) + ' ago' : !has ? 'no reading' : '';
        var lines = g.conds.map(function(x) {
            var now = pumpConditionNow(x.c);
            var op = (PUMP_OPS.find(function(o) { return o[0] === x.c.op; }) || [x.c.op, x.c.op])[1];
            var colour = now.holds === null ? '#9a7400' : now.holds ? '#2e7d32' : '#6c757d';
            return '<span style="color:' + colour + ';">' + (x.list === 'start' ? 'Start' : 'Stop') + ' if ' + op + ' '
                + escapeHtml(String(x.c.v)) + (now.holds === null ? '' : now.holds ? ' &#10003;' : ' &#10007;') + '</span>';
        }).join('<br>');
        return '<div class="card display-module col-sm-12 col-md-3 col-lg-3 ' + (mainShowing ? 'd-block' : 'd-none') + '" style="margin-bottom:20px;">' +
            '<div class="d-inline-flex card-header"><h4 style="margin:auto;">' + escapeHtml(c.d + ' ' + (f ? f.label : c.f)) + '</h4></div>' +
            '<h1 style="font-size:80px;' + (problem ? 'color:#9a7400;' : '') + '">' + (has ? fixed(v, 1) : '-') + '</h1>' +
            '<h5 class="card-footer"><span>' + escapeHtml(f ? f.units : '') + '</span><br><span style="font-size:14px;">' +
            (problem ? '<span style="color:#9a7400;">' + escapeHtml(problem) + '</span><br>' : '') + lines + '</span></h5></div>';
    }).join('');
    $('#gloria-rule-cards').html(html);
}

// ---- the nine status LEDs, as the board shows them (updateStatusLed() in Gloria.ino), grouped 4 | 4 | 1
// Each LED: its name and what each colour means. Colours arrive as "#rrggbb" (FastLED's CRGB values).
var LED_COLOURS = {'#008000': 'green', '#0000ff': 'blue', '#ff0000': 'red', '#ff8c00': 'orange', '#ffc800': 'yellow',
    '#ffffff': 'white', '#000000': 'off'};
var LED_SHOWN = {green: '#2ecc40', blue: '#1e6fff', red: '#e8262b', orange: '#ff8c00', yellow: '#ffc800', white: '#ffffff'};
var LED_INFO = [
    ['WiFi', {green: 'access point', blue: 'internet', orange: 'no internet', off: 'off'}],
    ['LoRa', {green: 'active', blue: 'relay mode', red: 'failed', white: 'sending'}],
    ['Annabelle', {green: 'heard', red: 'not heard'}],
    ['RTC Bat', {green: 'good', orange: 'low', red: 'replace'}],
    ['Flow', {blue: 'flowing', off: 'no flow'}],
    ['RS485', {green: 'all ok', red: 'one missing', off: 'none'}],
    ['Switch', {green: 'on', yellow: 'OFF', off: 'not read'}],
    ['Mode', {green: 'AUTO', blue: 'MANUAL'}],
    ['Pump', {green: 'running', yellow: 'data stale', off: 'off'}]
];

function showLeds(st) {
    if (!st.leds) return;  // firmware older than the LED row
    var stale = st.stale;
    var noPump = !mainCfg('pump', true).show, noFlow = !mainCfg('flow', true).show;  // not on this Gloria: lights left out
    function cell(i) {
        var name = LED_COLOURS[String(st.leds[i]).toLowerCase()] || 'off';
        var shown = LED_SHOWN[name];
        var text = (i === 8 && st.fault) ? 'no flow' : (LED_INFO[i][1][name] || name);
        var blink = i === 8 && st.fault;
        var dot = shown ? 'background:' + shown + ';box-shadow:0 0 6px ' + shown + ';' : 'background:#e3e6ea;border:1px solid #c8ccd2;';
        if (name === 'white') dot += 'border:1px solid #c8ccd2;';
        return '<div style="width:50px;text-align:center;flex:0 0 auto;">' +
            '<div class="' + (blink ? 'gloria-led-blink' : '') + '" style="width:18px;height:18px;border-radius:50%;margin:0 auto 3px auto;box-sizing:border-box;' + dot + '"></div>' +
            '<div style="font-size:10px;font-weight:bold;line-height:1.2;">' + LED_INFO[i][0] + '</div>' +
            '<div style="font-size:9px;color:#888;line-height:1.2;">' + text + '</div></div>';
    }
    function group(from, to) { var h = ''; for (var i = from; i < to; i++) if (!(i === 4 && noFlow) && !(i >= 6 && noPump)) h += cell(i); return '<div style="display:flex;">' + h + '</div>'; }
    var note = st.ledsDark === 'low battery' ? 'LEDs are off on the board (low battery)'
        : st.ledsDark === 'night' ? 'LEDs are dark on the board at night; this is what they stand for'
        : stale ? 'Pump LED yellow: a device the pump rule uses is not heard, pump off' : '';
    $('#gloria-leds').html('<div style="display:flex;flex-wrap:wrap;justify-content:center;column-gap:14px;row-gap:8px;">' +
        group(0, 4) + group(4, 8) + group(8, 9) + '</div>' +
        (note ? '<div style="text-align:center;font-size:11px;color:#9a7400;margin-top:4px;">' + note + '</div>' : ''));
}

// ---- the editor
function pumpOpenEditor() {
    if (typeof stopPowerInfo === 'function') stopPowerInfo();
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#pump-info').removeClass('d-none').addClass('d-block');
    $('#pump-message').text('');
    loadPumpData(function() {
        pumpEdit = JSON.parse(JSON.stringify(pumpData.rule));
        $('#pump-stale').val(Math.round(pumpEdit.stale / 60));
        $('#pump-dryrun').val(pumpEdit.dryRunSec);
        $('#pump-manualmin').val(pumpEdit.manualMin);
        $('#pump-manualminv').val(Number(pumpEdit.manualMinV).toFixed(1));
        $('#pump-autowhenlow').val(pumpEdit.autoWhenLow ? '1' : '0');
        $('#pump-solar').prop('checked', !!pumpEdit.solarPump);
        $('#pump-sunmin').val(pumpEdit.sunMinPct || 20);
        pumpDrawRows('start');
        pumpDrawRows('stop');
        pumpEditorRefresh();
    });
}

// Status, the heard devices and each row's "now" line - not the rows themselves, so nothing being typed is lost
function pumpEditorRefresh() {
    if (!pumpData || !pumpEdit) return;
    var st = pumpData.status;
    var status = $('#pump-status').empty();
    status.append($('<b>').text(pumpStatusText(st)));
    if (st.stale) status.append($('<div>').css('color', '#9a7400').text('Data stale: a device the rule uses is not heard - pump off'));
    if (st.fault) status.append($('<div>').css('color', '#c62828').text('Stopped: the pump ran with no flow. Clear the fault here or press START.'));
    if (st.sw1 === 'open') status.append($('<div>').css('color', '#c62828').text('Main switch is OFF, pump will not run'));
    if (pumpEdit.solarPump || (pumpData.rule && pumpData.rule.solarPump)) {
        var sunText = st.sunPct < 0 ? 'Sun not known (set the GPS and the clock): no flow counts as a fault'
            : 'Sun now ' + st.sunPct + ' %' + (st.sunLow ? ', below the pump\'s minimum: waiting for sun' : '');
        if (st.retrySec) sunText += ' · no flow, trying again in ' + Math.ceil(st.retrySec / 60) + ' min';
        status.append($('<div>').css('color', st.sunLow ? '#9a7400' : '').text(sunText));
    }
    pumpShowSunWhen();
    status.append($('<div>').text('Flow ' + fixed(st.flow, 1) + ' L/min · ' + fixed(st.total, 0) + ' L since start-up'));
    $('#pump-clear-fault').toggleClass('d-none', !st.fault);
    ['start', 'stop'].forEach(function(list) {
        pumpEdit[list].forEach(function(c, i) { pumpShowNow(list, i); });
    });
    pumpShowDevices();
}

function pumpShowDevices() {
    var box = $('#pump-devices').empty();
    var devices = pumpData.devices || [];
    if (!devices.length) { box.text('None yet. Devices appear here once Gloria has received their data.'); return; }
    devices.forEach(function(d) {
        var t = pumpType(d.t);
        var line = $('<div>').css('margin-bottom', '4px');
        line.append($('<b>').text(d.name));
        line.append(document.createTextNode(' (' + (t ? t.name : d.t) + ') heard ' + pumpAge(d.age) + ' ago, ' + d.rssi + ' dBm' + (d.stale ? ' - STALE' : '')));
        var vals = [];
        (t ? t.fields : []).forEach(function(f) {
            var v = d.values[f.id];
            if (v !== null && v !== undefined) vals.push(f.label + ' ' + Number(v).toFixed(1) + ' ' + f.units);
        });
        if (vals.length) line.append($('<div>').css({'color': '#6c757d', 'font-size': '12px'}).text(vals.join(' · ')));
        box.append(line);
    });
}

// Under "It needs a sun of at least X %" (2026-12-15, Ari): when today's sun is at X % by Gloria's own calculation
// (GetPumpData status.sunCurve, every 10 min from 00:00, local time), for the date and coordinates it has.
function pumpSunClock(min) {
    min = Math.round(min);
    var h = Math.floor(min / 60) % 24, m = min % 60;
    return (h % 12 || 12) + ':' + String(m).padStart(2, '0') + (h < 12 ? ' am' : ' pm');
}
function pumpShowSunWhen() {
    var el = $('#pump-sun-when');
    var curve = pumpData && pumpData.status && pumpData.status.sunCurve;
    var x = parseInt($('#pump-sunmin').val(), 10);
    if (!curve || !curve.length || isNaN(x)) { el.text(''); return; }
    // the minute the curve crosses x between two 10-min points (straight line between them)
    function cross(i) { var a = curve[i], b = curve[i + 1]; return i * 10 + (a === b ? 0 : (x - a) / (b - a) * 10); }
    var rise = null, set = null;
    for (var i = 0; i + 1 < curve.length; i++) {
        if (rise === null && curve[i] < x && curve[i + 1] >= x) rise = cross(i);
        if (curve[i] >= x && curve[i + 1] < x) set = cross(i);
    }
    var lat = currentData ? Number(currentData.latitude) : NaN, lon = currentData ? Number(currentData.longitude) : NaN;
    var where = isNaN(lat) || isNaN(lon) ? 'Gloria\'s coordinates' : 'coordinates ' + lat.toFixed(4) + ', ' + lon.toFixed(4);
    var today = new Date().toLocaleDateString(undefined, {day: 'numeric', month: 'short'});
    if (set === null) { el.text('At ' + x + ' %, given today\'s date (' + today + ') and ' + where + ', the sun does not reach ' + x + ' % today.'); return; }
    var nowMin = new Date().getHours() * 60 + new Date().getMinutes();
    el.text('At ' + x + ' %, given today\'s date (' + today + ') and ' + where + ', that would be at ' + pumpSunClock(set)
        + (set > nowMin ? ' tonight' : ' today (already passed)') + (rise !== null ? ' (the sun gets back to ' + x + ' % at ' + pumpSunClock(rise) + ').' : '.'));
}
$(document).on('input change', '#pump-sunmin', function() { pumpShowSunWhen(); });

function pumpShowNow(list, i) {
    var c = pumpEdit[list][i];
    var now = pumpConditionNow(c);
    var el = $('#pump-' + list + '-now-' + i);
    var holdsText = now.holds === null ? '' : now.holds ? ' — holds' : ' — does not hold';
    el.text(now.text + holdsText).css('color', now.holds === null ? '#9a7400' : now.holds ? '#2e7d32' : '#6c757d');
}

function pumpDrawRows(list) {
    var box = $('#pump-' + list + '-rows').empty();
    var conds = pumpEdit[list];
    if (!conds.length) box.append($('<div>').css({'color': '#6c757d', 'font-size': '13px', 'margin': '4px 0'}).text('None'));
    conds.forEach(function(c, i) {
        var row = $('<div>').css({'display': 'flex', 'flex-wrap': 'wrap', 'gap': '6px', 'align-items': 'center', 'padding': '6px 0', 'border-top': i ? '1px solid #e3e7e4' : '0'});
        row.append($('<span>').css('font-size', '13px').text(i === 0 ? 'When' : list === 'start' ? 'and' : 'or'));
        // device: the ones heard, plus this condition's own if it is not heard now
        var dev = $('<select class="form-select form-select-sm">').css('width', 'auto').attr('aria-label', 'Device');
        var seen = false;
        (pumpData.devices || []).forEach(function(d) {
            var t = pumpType(d.t);
            if (!t) return;
            var o = $('<option>').val(d.t + '|' + d.name).text(d.name);
            if (d.t === c.t && d.name === c.d) { o.prop('selected', true); seen = true; }
            dev.append(o);
        });
        if (!seen) dev.prepend($('<option>').val(c.t + '|' + c.d).text(c.d + ' (not heard)').prop('selected', true));
        dev.on('change', function() {
            var parts = dev.val().split('|');
            var newType = parts.shift();
            c.d = parts.join('|');
            if (newType !== c.t) { c.t = newType; var t = pumpType(newType); c.f = t && t.fields.length ? t.fields[0].id : ''; }
            pumpDrawRows(list);
        });
        row.append(dev);
        // variable of that device type
        var field = $('<select class="form-select form-select-sm">').css('width', 'auto').attr('aria-label', 'Variable');
        var t = pumpType(c.t);
        (t ? t.fields : []).forEach(function(f) { field.append($('<option>').val(f.id).text(pumpFieldText(f))); });
        field.val(c.f);
        field.on('change', function() { c.f = field.val(); pumpShowNow(list, i); });
        row.append(field);
        // comparison
        var op = $('<select class="form-select form-select-sm">').css('width', 'auto').attr('aria-label', 'Comparison');
        PUMP_OPS.forEach(function(o) { op.append($('<option>').val(o[0]).text(PUMP_OP_SYMBOL[o[0]] + ' (' + o[1] + ')')); });
        op.val(c.op);
        op.on('change', function() { c.op = op.val(); pumpShowNow(list, i); });
        row.append(op);
        // value
        var val = $('<input class="form-control form-control-sm" type="number" step="any">').css('width', '90px').attr('aria-label', 'Value').val(c.v);
        val.on('input', function() { c.v = parseFloat(val.val()); pumpShowNow(list, i); });
        row.append(val);
        var del = $('<button type="button" class="btn btn-outline-danger btn-sm" title="Remove">×</button>');
        del.on('click', function() { conds.splice(i, 1); pumpDrawRows(list); pumpEditorRefresh(); });
        row.append(del);
        row.append($('<div>').attr('id', 'pump-' + list + '-now-' + i).css({'width': '100%', 'font-size': '12px'}));
        box.append(row);
    });
    conds.forEach(function(c, i) { pumpShowNow(list, i); });
}

function pumpAddCondition(list) {
    if (pumpEdit[list].length >= 4) { alert('Up to 4 conditions'); return; }
    var devices = (pumpData.devices || []).filter(function(d) { return pumpType(d.t); });
    // the same device as the row above, else the first heard
    var prev = pumpEdit[list].length ? pumpEdit[list][pumpEdit[list].length - 1] : (pumpEdit.start[0] || null);
    var c;
    if (prev) {
        c = {t: prev.t, d: prev.d, f: prev.f, op: list === 'stop' ? '>=' : '<', v: prev.v};
    } else if (devices.length) {
        var t = pumpType(devices[0].t);
        c = {t: devices[0].t, d: devices[0].name, f: t.fields[0].id, op: '<', v: 0};
    } else {
        alert('No devices heard yet. A device appears once Gloria has received its data with this farm\'s authenticator code.');
        return;
    }
    pumpEdit[list].push(c);
    pumpDrawRows(list);
}

function pumpMessage(text, ok) {
    $('#pump-message').text(text).css('color', ok ? '#2e7d32' : '#c62828');
}

// An accepted code is kept for 10 minutes (Ari, 2026-11-27): the page sends it again by itself, and Gloria accepts
// the same code for 10 minutes after it first checked it (webCodeOk). Only in this page's memory: a reload forgets it.
var CODE_KEEP_MS = 10 * 60 * 1000;
var keptCode = null, keptCodeAt = 0;

function codeKept() { return keptCode && Date.now() - keptCodeAt < CODE_KEEP_MS ? keptCode : null; }

function codeAccepted(code) {
    if (code !== keptCode) { keptCode = code; keptCodeAt = Date.now(); }  // the 10 minutes run from the first use
    $('#pump-code').val('');
    showKeptCode();
}

function showKeptCode() {
    var kept = codeKept();
    var left = kept ? Math.ceil((CODE_KEEP_MS - (Date.now() - keptCodeAt)) / 60000) : 0;
    $('#pump-code').attr('placeholder', kept ? 'code kept for ' + left + ' more min' : '');
}

function pumpCode() {
    var code = $('#pump-code').val().trim();
    if (!code && codeKept()) return codeKept();
    if (!/^\d{6,8}$/.test(code)) { pumpMessage('Enter the authenticator code (6 digits)', false); return null; }
    return code;
}

function codeRejected(e) {
    var msg = e.responseText || '';
    if (/authenticator code/i.test(msg) && codeKept()) { keptCode = null; showKeptCode(); }  // expired on Gloria: ask again
    return msg;
}

function pumpSave() {
    var rule = {
        stale: Math.round(parseFloat($('#pump-stale').val()) * 60),
        dryRunSec: parseInt($('#pump-dryrun').val(), 10),
        manualMin: parseInt($('#pump-manualmin').val(), 10),
        manualMinV: parseFloat($('#pump-manualminv').val()),
        qfactor: (pumpData && pumpData.status && pumpData.status.q) || pumpEdit.qfactor,  // set with the Flow card's cog
        autoWhenLow: $('#pump-autowhenlow').val() === '1',
        solarPump: $('#pump-solar').is(':checked'),
        sunMinPct: parseInt($('#pump-sunmin').val(), 10),
        start: pumpEdit.start, stop: pumpEdit.stop
    };
    if (isNaN(rule.stale) || rule.stale < 60) { pumpMessage('Stale: at least 1 minute', false); return; }
    if (isNaN(rule.dryRunSec) || rule.dryRunSec < 2 || rule.dryRunSec > 255) { pumpMessage('No-flow time: 2 to 255 s', false); return; }
    if (isNaN(rule.manualMin) || rule.manualMin < 1) { pumpMessage('MANUAL time: at least 1 minute', false); return; }
    if (isNaN(rule.manualMinV) || rule.manualMinV < 9 || rule.manualMinV > 15) { pumpMessage('MANUAL battery: 9 to 15 V', false); return; }
    if (isNaN(rule.sunMinPct) || rule.sunMinPct < 1 || rule.sunMinPct > 90) { pumpMessage('Solar pump sun: 1 to 90 %', false); return; }
    if (isNaN(rule.qfactor) || rule.qfactor <= 0) { pumpMessage('Flow meter factor must be above 0', false); return; }
    var bad = rule.start.concat(rule.stop).find(function(c) { return typeof c.v !== 'number' || isNaN(c.v); });
    if (bad) { pumpMessage('Every condition needs a value', false); return; }
    if (!rule.start.length && !confirm('No start conditions: in AUTO the pump will never run. Save anyway?')) return;
    var code = pumpCode();
    if (!code) return;
    pumpMessage('Saving...', true);
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'SetPumpRule', rule: JSON.stringify(rule), code: code},
        success: function() {
            codeAccepted(code);
            pumpMessage('Saved', true);
            // applied on Gloria's next loop pass - read it back
            setTimeout(function() { loadPumpData(function() { pumpEdit = JSON.parse(JSON.stringify(pumpData.rule)); pumpDrawRows('start'); pumpDrawRows('stop'); pumpEditorRefresh(); }); }, 1500);
        },
        error: function(e) { pumpMessage(codeRejected(e) || 'Not saved', false); }
    });
}

function pumpClearFault() {
    var code = pumpCode();
    if (!code) return;
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'ClearPumpFault', code: code},
        success: function() { codeAccepted(code); pumpMessage('Fault cleared', true); setTimeout(function() { loadPumpData(pumpEditorRefresh); }, 1500); },
        error: function(e) { pumpMessage(codeRejected(e) || 'Not cleared', false); }
    });
}

$(document).on('click', '#pump-info-icon', pumpOpenEditor);
$(document).on('click', '#gloria-pump', pumpOpenEditor);
$(document).on('click', '#pump-start-add', function() { pumpAddCondition('start'); });
$(document).on('click', '#pump-stop-add', function() { pumpAddCondition('stop'); });
$(document).on('click', '#pump-save', pumpSave);
$(document).on('click', '#pump-clear-fault', pumpClearFault);
$(document).on('click', '#pump-info-close', function() { pumpEdit = null; refreshScreen(); });

// ---- RS485 sensors (2026-11-25) - the S under the P. /GloriaServlet?formName=GetSensors:
// {scanning, progress, autoAddress, badReplies, lastBadAddress, lastBadBaud,
//  devices:[{i, driver, name, addr, baud, fn, status, age, reads, fails, values:[{id,label,units,dec,v}], raw:[]}]}
// The S is grey with no sensors, green when all answer, red when one is missing.
var sensorsData = null;

function loadSensors(then) {
    $.ajax({
        type: 'GET', url: '/GloriaServlet', data: {formName: 'GetSensors'}, dataType: 'json',
        success: function(d) { sensorsData = d; if (then) then(); },
        error: function() { if (then === showSensorsCard) $('#sensors-status').html('<span style="color:#c62828">Could not read the sensors</span>'); }
    });
}

// Main screen: one card per RS485 soil probe - moisture big, soil temperature below (Ari, 2026-11-27). The buried
// rain-only reference first, then the soil test probe, then any other probe that reads moisture.
var SOIL_ROLE_ORDER = {soilref: 0, soiltest: 1, other: 2, rain: 3};
var SOIL_ROLE_TITLE = {soilref: 'Soil Reference', soiltest: 'Soil Test', other: 'Soil', rain: 'Soil'};

function showSoilCards() {
    var list = (sensorsData && sensorsData.devices || []).filter(function(d) {
        return (d.values || []).some(function(v) { return v.id === 'moist'; });
    }).sort(function(a, b) { return (SOIL_ROLE_ORDER[a.role] || 9) - (SOIL_ROLE_ORDER[b.role] || 9) || a.addr - b.addr; });
    // rebuilt every refresh, also while a panel is open (showSensorsCard): stay hidden then, like the other main cards
    var mainShowing = !$('#wifi-info').hasClass('d-none');
    var html = list.map(function(d) {
        function val(id) { var v = (d.values || []).find(function(x) { return x.id === id; }); return v && v.v !== null && v.v !== undefined ? v.v : null; }
        var moist = val('moist'), temp = val('temp');
        var down = d.status === 'missing';
        return '<div class="card display-module col-sm-12 col-md-3 col-lg-3 ' + (mainShowing ? 'd-block' : 'd-none') + '" style="margin-bottom:20px;">' +
            '<div class="d-inline-flex card-header"><h4 style="margin:auto;">' + (SOIL_ROLE_TITLE[d.role] || 'Soil') + ' Moisture</h4></div>' +
            '<h1 style="font-size:80px;' + (down ? 'color:#c62828;' : '') + '">' + (moist === null ? '-' : fixed(moist, 1)) + '</h1>' +
            '<h5 class="card-footer"><span>%</span><br><span style="font-size:14px;">' +
            (down ? 'not answering' : 'Soil temperature ' + (temp === null ? '-' : fixed(temp, 1) + ' &deg;C')) +
            ' &middot; #' + d.addr + '</span></h5></div>';
    }).join('');
    html += rs485MainCards(mainShowing);
    $('#gloria-soil-cards').html(html);
}

// ---- Main-screen cards for the RS485 values (2026-12-07): converter terminals and the ultrasonic, each with a
// "Show on main screen" checkbox and a name in the S card. Kept on Gloria (sensorsData.main, SetMainCard), keyed
// "<address>.<terminal>" or "<address>". Not set yet: flow meters, temperature probes and the ultrasonic show,
// pressure inputs do not (an analog input with nothing connected reads full scale).
function mainCfg(key, defShow) {
    var c = (sensorsData && sensorsData.main && sensorsData.main[key]) || {};
    return {show: c.show === undefined ? defShow : !!c.show, name: c.name || '', empty: c.empty, full: c.full, tank: c.tank, offset: c.offset || 0};
}

// Tank level from a pressure terminal (2026-12-29): {cm, pct, dry, fault}, null until the tank's depth is set.
// 1 kPa = 10.197 cm of water above the sensor; offset (mm) = the sensor's height above the tank bottom.
// A 0.5-4.5 V sensor (ratio 1000-9000) well outside that range is unplugged or broken: no level, not a full tank.
function tankLevel(m, kpa, cfg) {
    if (!cfg.tank) return null;
    if (kpa === null || m.ratio < 500 || m.ratio > 9500) return {fault: true};
    var head = kpa * 10.197, cm = Math.max(0, Math.max(0, head) + cfg.offset / 10);
    return {cm: cm, pct: Math.max(0, Math.min(100, cm / (cfg.tank / 10) * 100)), dry: head < 1};
}

function mainCard(title, big, unit, detail, down, visible) {
    return '<div class="card display-module col-sm-12 col-md-3 col-lg-3 ' + (visible ? 'd-block' : 'd-none') + '" style="margin-bottom:20px;">' +
        '<div class="d-inline-flex card-header"><h4 style="margin:auto;">' + escapeHtml(title) + '</h4></div>' +
        '<h1 style="font-size:80px;' + (down ? 'color:#c62828;' : '') + '">' + big + '</h1>' +
        '<h5 class="card-footer"><span>' + unit + '</span><br><span style="font-size:14px;">' + (down ? 'not answering' : detail) + '</span></h5></div>';
}

function waterLevel(dist, cfg) {  // {cm, pct} from the ultrasonic's distance and the trough's empty / full distances
    if (dist === null || !cfg.empty) return null;
    var cm = Math.max(0, (cfg.empty - dist) / 10);
    var pct = cfg.full ? Math.max(0, Math.min(100, (cfg.empty - dist) / (cfg.empty - cfg.full) * 100)) : null;
    return {cm: cm, pct: pct};
}

function rs485MainCards(visible) {
    var list = (sensorsData && sensorsData.devices || []).slice().sort(function(a, b) { return a.addr - b.addr; });
    var h = '';
    list.forEach(function(s) {
        var down = s.status === 'missing';
        if (s.conv) {
            s.conv.terminals.forEach(function(m) {
                var t = m.t, key = s.addr + '.' + t;
                if (m.type === 'flow') {
                    var cf = mainCfg(key, true);
                    if (cf.show) h += mainCard(cf.name || 'Flow S' + t, fixed(convValue(s, 'flow' + t), 1), 'L/min',
                        fixed(convValue(s, 'vol' + t), 0) + ' L since start-up', down, visible);
                } else if (m.type === 'analog') {
                    var cp = mainCfg(key, false), p = convValue(s, 'kpa' + t), tl = tankLevel(m, p, cp);
                    if (cp.show && tl) h += mainCard(cp.name || 'Tank Level', tl.fault ? '-' : fixed(tl.cm, 0), 'cm of water',
                        tl.fault ? 'check the pressure sensor and its wires' : fixed(tl.pct, 0) + '% full' + (tl.dry ? ' &middot; at or below the sensor' : ''), down, visible);
                    else if (cp.show) h += mainCard(cp.name || 'Pressure S' + t, fixed(p, 1), 'kPa',
                        p === null ? '' : fixed(p / 6.895, 2) + ' psi &middot; ' + fixed(p / 9.807, 2) + ' m of water', down, visible);
                } else if (m.type === 'DS18B20') {
                    var ct = mainCfg(key, true);
                    if (ct.show) h += mainCard(ct.name || 'Water Temperature', fixed(convValue(s, 'temp' + t), 1), '&deg;C', 'S' + t, down, visible);
                }
            });
        } else if (s.driver === 'irrain') {
            var cr = mainCfg(String(s.addr), true), r = sensorsData.rain || {};
            if (cr.show) h += mainCard(cr.name || 'Rain Today', fixed(r.today, 1), 'mm',
                (r.raining ? '<b>raining now</b>' : rainLast(r)) + ' &middot; <b>' + fixed(r.rate, 1) + ' mm/h</b><br>last 10 min ' + fixed(r.last10, 1)
                + ' mm &middot; last hour ' + fixed(r.last60, 1) + ' mm<br>yesterday ' + fixed(r.yesterday, 1) + ' mm', down, visible);
        } else if (s.driver === 'dypa02') {
            var cu = mainCfg(String(s.addr), true);
            if (!cu.show) return;
            var dist = convValue(s, 'dist'), lv = waterLevel(dist, cu);
            if (lv) h += mainCard(cu.name || 'Water Level', fixed(lv.cm, 0), 'cm of water',
                (lv.pct === null ? '' : fixed(lv.pct, 0) + '% full &middot; ') + 'sensor ' + fixed(dist / 10, 0) + ' cm above the water', down, visible);
            else h += mainCard(cu.name || 'Distance to Water', dist === null ? '-' : fixed(dist / 10, 0), 'cm',
                dist === null ? 'no echo: check the sensor faces the water' : 'set the trough depth under S to see the water level', down, visible);
        }
    });
    return h;
}

// RS485 rain sensor (2027-01-01): Gloria's own totals, sensorsData.rain = {total, today, yesterday, rate (mm/h), last10, last60, raining, lastAgo (s)}
function rainLast(r) {
    var s = r.lastAgo;
    if (s === undefined) return 'no rain yet';
    return 'last rain ' + (s < 5400 ? Math.max(1, Math.round(s / 60)) + ' min' : s < 172800 ? Math.round(s / 3600) + ' h' : Math.round(s / 86400) + ' days') + ' ago';
}

function rainSettings(s) {
    var r = sensorsData.rain || {}, key = String(s.addr);
    function row(label, v, units) { return '<tr><td>' + label + '</td><td style="text-align:right;">' + fixed(v, 1) + '</td><td>' + (units || 'mm') + '</td></tr>'; }
    return '<table class="table table-sm" style="margin:4px 0 0 0;font-size:14px;">' + row('Rate', r.rate, 'mm/h') + row('Last 10 minutes', r.last10) + row('Last hour', r.last60) + row('Today', r.today) + row('Yesterday', r.yesterday) + row('Total', r.total) + '</table>'
        + '<div style="font-size:13px;">' + (r.raining ? '<b>Raining now</b>' : rainLast(r).replace(/^./, function(c) { return c.toUpperCase(); }))
        + ' <button class="btn btn-link btn-sm rain-reset" type="button" style="float:right;padding:0;font-size:13px;">Reset rain</button></div>'
        + mainSettings(key, mainCfg(key, true), 'Rain Today');
}

$(document).on('click', '.rain-reset', function() {
    if (confirm('Set today, yesterday and the total back to 0?')) sensorsPost({formName: 'ResetRain'}, 'Rain reset to 0');
});

function showSensorsIcon() {
    showSoilCards();
    var list = sensorsData && sensorsData.devices || [];
    var missing = list.some(function(d) { return d.status === 'missing'; });
    $('#sensors-icon-letter').css('color', !list.length ? '#6c757d' : missing ? '#c62828' : '#2e7d32');
}

function sensorAge(s) { return s < 0 ? 'not read yet' : s < 90 ? s + ' s ago' : Math.round(s / 60) + ' min ago'; }

function escapeHtml(t) { return String(t).replace(/[&<>"]/g, function(c) { return {'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'}[c]; }); }

function showSensorsCard() {
    showSensorsIcon();
    var d = sensorsData;
    if (!d) return;
    var st = d.devices.length + ' sensor' + (d.devices.length === 1 ? '' : 's');
    if (d.scanning) st += ' &middot; <b>scanning ' + d.progress + '%</b>';
    if (d.badReplies) st += ' &middot; <span style="color:#c62828">' + d.badReplies + ' garbled replies (last from address ' + d.lastBadAddress + ', ' + d.lastBadBaud
        + ' baud): two sensors on one address, A/B swapped, or noise</span>';
    // As GetSensors on serial (2027-01-01): Gloria hears its own requests back through the Clipsall board, so none
    // heard = the wiring to that board, heard but no sensor = the sensor side
    if (d.requests) st += '<br><span style="font-size:12px;color:' + (d.echoes ? '#6c757d' : '#c62828') + '">Own echo heard on ' + d.echoes + ' of ' + d.requests + ' requests'
        + (!d.echoes ? ': check the TX, DE, RX and power wires to the RS485 board' : !d.devices.length ? ': the RS485 board works, check the sensor\'s power and A/B wires' : '') + '</span>';
    $('#sensors-status').html(st);
    if (!$('#sensors-auto-address').is(':focus')) $('#sensors-auto-address').prop('checked', !!d.autoAddress);
    $('#sensors-addr-msg').html(d.addrMsg ? 'Address change: ' + escapeHtml(d.addrMsg) + (d.addrBusy ? ' <b>(running)</b>' : '') : '');
    // The card refreshes itself: leave the list alone while a role is being picked or an address typed
    if ($('#sensors-list').find(':focus').length || $('#sensors-list .sensors-addr-form:visible').length || $('#sensors-list .conv-dirty').length) return;
    var roles = d.roles || [];
    var h = '';
    if (!d.devices.length) h = '<p>No sensors found yet. Check sensor power and the A/B wires (swap them if unsure), then press Scan now.</p>';
    d.devices.forEach(function(s) {
        var colour = s.status === 'ok' ? '#2e7d32' : s.status === 'missing' ? '#c62828' : '#6c757d';
        h += '<div class="card" style="margin-bottom:8px;"><div class="card-body" style="padding:8px;">';
        h += '<div><b>' + escapeHtml(s.name) + '</b> <span style="color:' + colour + '">' + s.status + '</span>'
            + '<button class="btn btn-link btn-sm sensors-forget" data-i="' + s.i + '" type="button" style="float:right;padding:0;">Forget</button></div>';
        h += '<div style="font-size:12px;color:#6c757d;">Address ' + s.addr + ' &middot; ' + s.baud + ' baud &middot; ' + sensorAge(s.age)
            + ' &middot; ' + s.reads + ' reads, ' + s.fails + ' failed'
            + ' <button class="btn btn-link btn-sm sensors-addr-open" data-i="' + s.i + '" type="button" style="padding:0 0 0 6px;font-size:12px;vertical-align:baseline;">Change address</button></div>';
        if (!s.conv) {
            h += '<div style="font-size:13px;margin-top:4px;">Used as <select class="sensors-role" data-i="' + s.i + '" style="font-size:13px;">';
            roles.forEach(function(r) { h += '<option value="' + r.id + '"' + (r.id === s.role ? ' selected' : '') + '>' + escapeHtml(r.name) + '</option>'; });
            h += '</select></div>';
        }
        var unknown = s.driver === 'unknown';
        h += '<div class="sensors-addr-form" data-i="' + s.i + '" style="display:none;font-size:13px;margin-top:6px;padding:6px;border:1px solid #dee2e6;border-radius:4px;">'
            + 'New address (1-247): <input class="sensors-addr-new" type="number" min="1" max="247" style="width:70px;"> '
            + (unknown ? '<br>Address register <input class="sensors-addr-reg" type="text" value="0x07D0" style="width:80px;"> '
                       + 'function <select class="sensors-addr-fn"><option value="6">06</option><option value="16">10 (16)</option></select>'
                       + '<div style="color:#6c757d;">No driver for this model yet: 0x07D0 with function 06 is the usual layout; check its manual.</div>'
                       : s.conv ? '<div style="color:#6c757d;">A sensor converter uses 20-35. Its address switches 5-8 are added to what you set here.</div>'
                       : '<span style="color:#6c757d;">(the model\'s own address register)</span>')
            + '<div style="margin-top:4px;"><button class="btn btn-primary btn-sm sensors-addr-go" data-i="' + s.i + '" type="button">Move</button> '
            + '<button class="btn btn-link btn-sm sensors-addr-cancel" type="button">Cancel</button></div></div>';
        if (s.conv) {
            h += converterBlock(s, d.calMsg);
        } else if (s.driver === 'irrain') {
            h += rainSettings(s);
        } else if (s.values) {
            h += '<table class="table table-sm" style="margin:4px 0 0 0;font-size:14px;">';
            s.values.forEach(function(v) {
                h += '<tr><td>' + escapeHtml(v.label) + '</td><td style="text-align:right;">' + (v.v === undefined ? '--' : Number(v.v).toFixed(v.dec))
                    + '</td><td>' + escapeHtml(v.units) + '</td></tr>';
            });
            h += '</table>';
        }
        if (s.driver === 'dypa02') h += ultrasonicSettings(s);
        if (s.driver === 'unknown') {
            h += '<div style="font-size:13px;margin-top:4px;">Not a known model yet. '
                + (s.fn ? 'Function ' + s.fn + ', registers from 0: <code>' + s.raw.join(' ') + '</code>. Change what it measures and watch which register moves; '
                        : 'It only answers with Modbus exceptions; ')
                + 'a driver for it can then be added to the firmware.</div>';
        }
        h += '</div></div>';
    });
    $('#sensors-list').html(h);
}

// A short popup at the top of the screen (2026-12-10: Forget gave no feedback you could see - the S card's message
// line is easy to miss). Gone after 3 s or on a tap. Text only, never HTML.
var toastTimer = null;
function toast(text, error) {
    var t = $('#gloria-toast');
    if (!t.length) {
        t = $('<div id="gloria-toast" role="status"></div>').css({position: 'fixed', top: '16px', left: '50%', transform: 'translateX(-50%)',
            zIndex: 2000, maxWidth: '90%', padding: '10px 18px', borderRadius: '6px', color: '#fff', fontSize: '15px',
            boxShadow: '0 2px 10px rgba(0,0,0,0.3)', textAlign: 'center', cursor: 'pointer', display: 'none'})
            .on('click', function() { $(this).fadeOut(150); });
        $('body').append(t);
    }
    t.text(text).css('background', error ? '#c62828' : '#2e7d32').stop(true, true).fadeIn(150);
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function() { t.fadeOut(300); }, 3000);
}

function sensorsPost(data, okText) {
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: data,
        success: function() { $('#sensors-message').html(okText); toast(okText); setTimeout(function() { loadSensors(showSensorsCard); }, 1000); },
        error: function(x) {
            $('#sensors-message').html('<span style="color:#c62828">' + escapeHtml(x.responseText || 'Failed') + '</span>');
            toast(x.responseText || 'Failed', true);
        }
    });
}

// ---- RS485SensorConverter boards (2026-12-07) in the S card: each terminal in plain words with its reading, the
// flow meter's q factor (with a calibration wizard) and the pressure sensor's range. JSON: s.conv = {version, dip,
// status, uptimeMin, terminals:[{t, type ('-', analog, flow, DS18B20), pulses, totalPulses, ratio, centiC, q,
// calibrating, fullKPa}]}, values ids flowN / volN / kpaN / tempN; d.calMsg = the last calibration's outcome.
var FLOW_METERS = [{q: 1.05, name: 'YF-G1 DN25 (1 inch)'}, {q: 0.45, name: 'DN40 (1 1/2 inch)'}, {q: 0.2, name: 'DN50 (2 inch)'}];
var PRESSURE_RANGES = [{kpa: 34.47, name: '0-5 psi (0-34.5 kPa)'}, {kpa: 103.4, name: '0-15 psi (0-103 kPa)'}, {kpa: 206.8, name: '0-30 psi (0-207 kPa)'},
    {kpa: 413.7, name: '0-60 psi (0-414 kPa)'}, {kpa: 689.5, name: '0-100 psi (0-690 kPa)'}, {kpa: 1200, name: '0-1.2 MPa (0-1200 kPa)'}];

function convValue(s, id) {
    var v = (s.values || []).find(function(x) { return x.id === id; });
    return v && v.v !== undefined && v.v !== null ? v.v : null;
}

function converterBlock(s, calMsg) {
    var c = s.conv, a = s.addr;
    var h = '<div style="font-size:12px;color:#6c757d;margin-top:2px;">Board firmware ' + (c.version / 100).toFixed(2) + ' &middot; running '
        + (c.uptimeMin < 120 ? c.uptimeMin + ' min' : Math.round(c.uptimeMin / 60) + ' h') + '</div>';
    c.terminals.forEach(function(m) {
        var t = m.t, box = 'border-top:1px solid #dee2e6;padding:6px 0 4px 0;margin-top:6px;font-size:14px;';
        var attrs = ' data-addr="' + a + '" data-t="' + t + '"';
        if (m.type === 'flow') {
            var f = convValue(s, 'flow' + t), vol = convValue(s, 'vol' + t);
            var preset = FLOW_METERS.find(function(x) { return Math.abs(x.q - m.q) < 0.0005; });
            h += '<div style="' + box + '"><b>S' + t + ' Flow meter</b> <span style="float:right;"><b>' + fixed(f, 2) + '</b> L/min</span>'
                + '<div style="font-size:12px;color:#6c757d;">' + fixed(vol, 1) + ' L since Gloria started &middot; ' + fixed(m.q * 60, 1) + ' pulses per litre</div>';
            h += '<div style="margin-top:4px;">Meter <select class="conv-meter"' + attrs + ' style="font-size:13px;">';
            FLOW_METERS.forEach(function(x) { h += '<option value="' + x.q + '"' + (preset === x ? ' selected' : '') + '>' + x.name + '</option>'; });
            h += '<option value=""' + (preset ? '' : ' selected') + '>Calibrated / other</option></select>'
                + ' q <input class="conv-q" type="number" step="0.001" min="0.001"' + attrs + ' value="' + Number(m.q).toFixed(3) + '" style="width:80px;">'
                + ' <button class="btn btn-outline-primary btn-sm conv-q-save"' + attrs + ' type="button">Save</button></div>';
            if (m.calibrating) {
                h += '<div style="margin-top:6px;padding:6px;border:1px solid #f9a825;border-radius:4px;background:#fffde7;">'
                    + '<b>Calibrating:</b> ' + (m.calPulses !== undefined ? m.calPulses : '?') + ' pulses counted so far.<br>'
                    + 'When the bucket is filled, shut the water off, measure it and enter it here:<br>'
                    + '<input class="conv-cal-ml" type="number" min="1" step="1"' + attrs + ' style="width:100px;"> mL '
                    + '<button class="btn btn-primary btn-sm conv-cal-finish"' + attrs + ' type="button">Finish</button> '
                    + '<button class="btn btn-link btn-sm conv-cal-cancel"' + attrs + ' type="button">Cancel</button></div>';
            } else {
                h += '<div style="margin-top:4px;"><button class="btn btn-link btn-sm conv-cal-open"' + attrs + ' type="button" style="padding:0;">Calibrate with a bucket</button></div>'
                    + '<div class="conv-cal-intro"' + attrs + ' style="display:none;margin-top:4px;padding:6px;border:1px solid #dee2e6;border-radius:4px;font-size:13px;">'
                    + '1. Have a bucket or container you can measure (10 litres or more is best).<br>'
                    + '2. Press Start, then let the water run through the meter into the bucket.<br>'
                    + '3. Shut the water off, measure what is in the bucket, enter it and press Finish.<br>'
                    + '<button class="btn btn-primary btn-sm conv-cal-start"' + attrs + ' type="button" style="margin-top:4px;">Start</button> '
                    + '<button class="btn btn-link btn-sm conv-cal-close" type="button" style="margin-top:4px;">Cancel</button></div>';
            }
            if (calMsg && new RegExp('^S' + t + ' on ' + a + '[: ]').test(calMsg))
                h += '<div style="font-size:12px;margin-top:4px;color:#6c757d;">Last calibration: ' + escapeHtml(calMsg.replace(/^S\d+ on \d+:? ?/, '')) + '</div>';
            h += '</div>';
        } else if (m.type === 'analog') {
            var p = convValue(s, 'kpa' + t);
            var rp = PRESSURE_RANGES.find(function(x) { return Math.abs(x.kpa - m.fullKPa) < 0.05; });
            h += '<div style="' + box + '"><b>S' + t + ' Pressure sensor</b> <span style="float:right;"><b>' + fixed(p, 1) + '</b> kPa</span>'
                + '<div style="font-size:12px;color:#6c757d;">' + (p === null ? '-' : fixed(p / 6.895, 2) + ' psi &middot; ' + fixed(p / 9.807, 2) + ' m of water')
                + ' &middot; sensor output ' + fixed(m.ratio / 10000 * 5, 2) + ' V</div>';
            h += '<div style="margin-top:4px;">Range <select class="conv-range"' + attrs + ' style="font-size:13px;">';
            PRESSURE_RANGES.forEach(function(x) { h += '<option value="' + x.kpa + '"' + (rp === x ? ' selected' : '') + '>' + x.name + '</option>'; });
            h += '<option value=""' + (rp ? '' : ' selected') + '>Other</option></select>'
                + ' <input class="conv-kpa" type="number" step="0.01" min="0.01"' + attrs + ' value="' + Number(m.fullKPa).toFixed(2) + '" style="width:80px;"> kPa at 4.5 V'
                + ' <button class="btn btn-outline-primary btn-sm conv-kpa-save"' + attrs + ' type="button">Save</button></div>'
                + '<div style="font-size:12px;color:#6c757d;">For 0.5-4.5 V pressure sensors on 5 V. Nothing connected reads as full scale.</div>' + tankSettings(a + '.' + t, m, p) + '</div>';
        } else if (m.type === 'DS18B20') {
            var tc = convValue(s, 'temp' + t);
            h += '<div style="' + box + '"><b>S' + t + ' Temperature probe</b> <span style="float:right;"><b>' + fixed(tc, 1) + '</b> &deg;C</span>'
                + (tc === null ? '<div style="font-size:12px;color:#c62828;">No reading: check the probe and its wires</div>' : '') + '</div>';
        } else {
            h += '<div style="' + box + 'color:#6c757d;"><b>S' + t + '</b> not fitted on this board</div>';
        }
        if (m.type === 'flow' || m.type === 'analog' || m.type === 'DS18B20')
            h = h.replace(/<\/div>$/, mainSettings(a + '.' + t, mainCfg(a + '.' + t, m.type !== 'analog'),
                m.type === 'flow' ? 'Flow S' + t : m.type === 'analog' ? (mainCfg(a + '.' + t, false).tank ? 'Tank Level' : 'Pressure S' + t) : 'Water Temperature') + '</div>');
    });
    h += '<div style="font-size:12px;color:#6c757d;margin-top:6px;">What each terminal is comes from the board\'s switches 1-4 and jumpers: '
        + 'ON + jumper on = flow meter or temperature probe, OFF + jumper off = pressure sensor.</div>';
    return h;
}

function mainSettings(key, cfg, defName) {
    var k = ' data-key="' + key + '"';
    return '<div style="margin-top:4px;font-size:13px;"><label style="margin-right:8px;"><input class="main-show" type="checkbox"' + k + (cfg.show ? ' checked' : '')
        + '> Show on main screen</label> as <input class="main-name" type="text" maxlength="24"' + k + ' value="' + escapeHtml(cfg.name)
        + '" placeholder="' + escapeHtml(defName) + '" style="width:130px;"> <button class="btn btn-outline-primary btn-sm main-name-save"' + k + ' type="button">Save</button></div>';
}

function tankSettings(key, m, kpa) {  // a pressure sensor at the bottom of a tank; shown in cm, kept in mm
    var cfg = mainCfg(key, false), k = ' data-key="' + key + '"', lv = tankLevel(m, kpa, cfg);
    return '<div style="margin-top:6px;font-size:13px;">'
        + (!lv ? '' : lv.fault ? '<b style="color:#c62828;">No water level: check the pressure sensor and its wires</b><br>'
            : '<b>Water level ' + fixed(lv.cm, 0) + ' cm (' + fixed(lv.pct, 0) + '% full)</b><br>')
        + 'In a tank, to see the water level:<br>'
        + 'water depth when full <input class="main-tank" type="number" min="10" max="10000" step="0.1"' + k + ' value="' + (cfg.tank ? cfg.tank / 10 : '') + '" style="width:80px;"> cm<br>'
        + 'sensor height above the tank bottom <input class="main-offset" type="number" min="-100" max="1000" step="0.1"' + k + ' value="' + cfg.offset / 10 + '" style="width:80px;"> cm'
        + ' <button class="btn btn-outline-primary btn-sm main-tank-save"' + k + ' type="button">Save</button>'
        + '<div style="color:#6c757d;">If the level is a few cm off a dipstick reading, correct it with the sensor height. Leave the depth empty to show kPa.</div></div>';
}

function ultrasonicSettings(s) {
    var key = String(s.addr), cfg = mainCfg(key, true), k = ' data-key="' + key + '"';
    var dist = convValue(s, 'dist'), lv = waterLevel(dist, cfg);
    return '<div style="border-top:1px solid #dee2e6;margin-top:6px;padding-top:6px;font-size:13px;">'
        + (lv ? '<b>Water level ' + fixed(lv.cm, 0) + ' cm' + (lv.pct === null ? '' : ' (' + fixed(lv.pct, 0) + '% full)') + '</b><br>' : '')
        + 'Trough, measured from the sensor:<br>'
        + 'to the bottom when empty <input class="main-empty" type="number" min="30" max="10000"' + k + ' value="' + (cfg.empty || '') + '" style="width:80px;"> mm'
        + (dist !== null ? ' <button class="btn btn-link btn-sm main-empty-now"' + k + ' data-dist="' + dist + '" type="button" style="padding:0;font-size:13px;">use now (' + dist + ')</button>' : '') + '<br>'
        + 'to the water when full <input class="main-full" type="number" min="30" max="10000"' + k + ' value="' + (cfg.full || '') + '" style="width:80px;"> mm'
        + (dist !== null ? ' <button class="btn btn-link btn-sm main-full-now"' + k + ' data-dist="' + dist + '" type="button" style="padding:0;font-size:13px;">use now (' + dist + ')</button>' : '')
        + ' <button class="btn btn-outline-primary btn-sm main-trough-save"' + k + ' type="button">Save</button>'
        + '<div style="color:#6c757d;">Empty alone gives the water depth; full as well gives % full. The sensor cannot see closer than 3 cm.</div>'
        + mainSettings(key, cfg, lv || cfg.empty ? 'Water Level' : 'Distance to Water') + '</div>';
}

function mainField(cls, key) { return $('#sensors-list .' + cls + '[data-key="' + key + '"]'); }

$(document).on('change input', '.main-name, .main-empty, .main-full, .main-tank, .main-offset', function() { $(this).addClass('conv-dirty'); });
$(document).on('change', '.main-show', function() {
    convPost({formName: 'SetMainCard', key: $(this).data('key'), show: $(this).is(':checked') ? 1 : 0},
        $(this).is(':checked') ? 'Shown on the main screen' : 'Taken off the main screen');
});
$(document).on('click', '.main-name-save', function() {
    var key = String($(this).data('key'));
    convPost({formName: 'SetMainCard', key: key, name: mainField('main-name', key).val().trim()}, 'Name saved');
});
$(document).on('click', '.main-empty-now, .main-full-now', function() {
    var key = String($(this).data('key'));
    mainField($(this).hasClass('main-empty-now') ? 'main-empty' : 'main-full', key).val($(this).data('dist')).addClass('conv-dirty');
});
$(document).on('click', '.main-trough-save', function() {
    var key = String($(this).data('key'));
    convPost({formName: 'SetMainCard', key: key, empty: mainField('main-empty', key).val(), full: mainField('main-full', key).val()}, 'Trough saved');
});

$(document).on('click', '.main-tank-save', function() {
    var key = String($(this).data('key')), tank = mainField('main-tank', key).val(), off = mainField('main-offset', key).val();
    var data = {formName: 'SetMainCard', key: key, tank: tank === '' ? '' : Math.round(tank * 10), offset: off === '' ? '' : Math.round(off * 10)};
    if (tank !== '' && !mainCfg(key, false).tank) data.show = 1;  // set up as a tank: put it on the main screen
    convPost(data, 'Tank saved');
});

function convPost(data, okText) {
    $('#sensors-list .conv-dirty').removeClass('conv-dirty');
    sensorsPost(data, okText);
}

$(document).on('change input', '.conv-meter, .conv-q, .conv-range, .conv-kpa, .conv-cal-ml', function() { $(this).addClass('conv-dirty'); });
$(document).on('change', '.conv-meter', function() {
    if ($(this).val()) $('#sensors-list .conv-q[data-addr="' + $(this).data('addr') + '"][data-t="' + $(this).data('t') + '"]').val(Number($(this).val()).toFixed(3)).addClass('conv-dirty');
});
$(document).on('change', '.conv-range', function() {
    if ($(this).val()) $('#sensors-list .conv-kpa[data-addr="' + $(this).data('addr') + '"][data-t="' + $(this).data('t') + '"]').val(Number($(this).val()).toFixed(2)).addClass('conv-dirty');
});
$(document).on('click', '.conv-q-save', function() {
    var a = $(this).data('addr'), t = $(this).data('t');
    var q = $('#sensors-list .conv-q[data-addr="' + a + '"][data-t="' + t + '"]').val();
    convPost({formName: 'SetConverterSetting', addr: a, t: t, q: q}, 'S' + t + ' flow meter saved');
});
$(document).on('click', '.conv-kpa-save', function() {
    var a = $(this).data('addr'), t = $(this).data('t');
    var k = $('#sensors-list .conv-kpa[data-addr="' + a + '"][data-t="' + t + '"]').val();
    convPost({formName: 'SetConverterSetting', addr: a, t: t, fullKPa: k}, 'S' + t + ' pressure range saved');
});
$(document).on('click', '.conv-cal-open', function() {
    $('#sensors-list .conv-cal-intro[data-addr="' + $(this).data('addr') + '"][data-t="' + $(this).data('t') + '"]').show().addClass('conv-dirty');
});
$(document).on('click', '.conv-cal-close', function() { $(this).closest('.conv-cal-intro').hide().removeClass('conv-dirty'); loadSensors(showSensorsCard); });
$(document).on('click', '.conv-cal-start', function() {
    convPost({formName: 'CalibrateFlow', action: 'start', addr: $(this).data('addr'), t: $(this).data('t')}, 'Calibration started: let the water run into the bucket');
});
$(document).on('click', '.conv-cal-finish', function() {
    var a = $(this).data('addr'), t = $(this).data('t');
    var ml = $('#sensors-list .conv-cal-ml[data-addr="' + a + '"][data-t="' + t + '"]').val();
    if (!(Number(ml) > 0)) { $('#sensors-message').html('<span style="color:#c62828">Enter how many mL went into the bucket</span>'); return; }
    convPost({formName: 'CalibrateFlow', action: 'stop', addr: a, t: t, ml: ml}, 'Working out the q factor...');
});
$(document).on('click', '.conv-cal-cancel', function() {
    convPost({formName: 'CalibrateFlow', action: 'cancel', addr: $(this).data('addr'), t: $(this).data('t')}, 'Calibration cancelled');
});

$(document).on('click', '#sensors-info-icon', function() {
    if (!$('#sensors-info').hasClass('d-none')) { refreshScreen(); return; }  // S again: back to the main screen
    stopPowerInfo();
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#sensors-info').removeClass('d-none').addClass('d-block');
    $('#sensors-message').html('');
    loadSensors(showSensorsCard);
});
$(document).on('click', '#sensors-info-close, #sensors-info-close-top', function() { refreshScreen(); });
$(document).on('click', '#sensors-scan', function() { sensorsPost({formName: 'ScanSensors', full: 0}, 'Quick scan started'); });
$(document).on('click', '#sensors-full-scan', function() { sensorsPost({formName: 'ScanSensors', full: 1}, 'Full scan started (about 2 minutes)'); });
$(document).on('change', '#sensors-auto-address', function() {
    sensorsPost({formName: 'SetSensorAutoAddress', on: $(this).is(':checked') ? 1 : 0}, 'Saved');
});
$(document).on('change', '.sensors-role', function() {
    var sel = $(this);
    sensorsPost({formName: 'SetSensorRole', i: sel.data('i'), role: sel.val()}, 'Role saved');
    sel.blur();
});
$(document).on('click', '.sensors-addr-open', function() {
    $('#sensors-list .sensors-addr-form[data-i="' + $(this).data('i') + '"]').show().find('.sensors-addr-new').focus();
});
$(document).on('click', '.sensors-addr-cancel', function() { $(this).closest('.sensors-addr-form').hide(); loadSensors(showSensorsCard); });
$(document).on('click', '.sensors-addr-go', function() {
    var f = $(this).closest('.sensors-addr-form');
    var data = {formName: 'SetSensorAddress', i: $(this).data('i'), addr: f.find('.sensors-addr-new').val()};
    if (f.find('.sensors-addr-reg').length) { data.reg = f.find('.sensors-addr-reg').val(); data.fn = f.find('.sensors-addr-fn').val(); }
    f.hide();
    sensorsPost(data, 'Address change started');
});
$(document).on('click', '.sensors-forget', function() {
    sensorsPost({formName: 'ForgetSensor', i: $(this).data('i')}, 'Forgotten (it comes back at the next scan if it is still plugged in)');
});

// ---- Gloria's own flow meter on J6 pin 1 / GPIO23 (2026-12-09): the cog on the Flow card. q factor (a meter size
// or typed in), bucket calibration (Gloria counts the pulses between Start and Finish: q = pulses / (60 x litres)),
// and Show on main screen + name (SetMainCard key "flow"). Data: GetPumpData status flow, total, pulses, q, cal
// {pulses, sec} while calibrating, calMsg = the last calibration's outcome.
function showFlowInfo(fillInputs) {
    if (!pumpData) return;
    var st = pumpData.status, q = st.q;
    $('#flow-now').text(fixed(st.flow, 2));
    $('#flow-detail').text(flowTotalText(st.total) + ' L ' + flowSinceText(st.totalSince) + ' \u00b7 ' + st.pulses + ' pulses \u00b7 q ' + Number(q).toFixed(3)
        + ' (' + fixed(q * 60, 1) + ' pulses per litre)');
    if (fillInputs || !$('#flow-q').hasClass('conv-dirty')) {
        var preset = FLOW_METERS.find(function(x) { return Math.abs(x.q - q) < 0.0005; });
        var h = '';
        FLOW_METERS.forEach(function(x) { h += '<option value="' + x.q + '"' + (preset === x ? ' selected' : '') + '>' + x.name + '</option>'; });
        $('#flow-meter').html(h + '<option value=""' + (preset ? '' : ' selected') + '>Calibrated / other</option>');
        $('#flow-q').val(Number(q).toFixed(3)).removeClass('conv-dirty');
    }
    var pin = st.flowPin === 32 ? 32 : 23;
    $('#flow-pin-label').text(pin === 32 ? 'J6 pin 2' : 'J6 pin 1');
    if (fillInputs || !$('#flow-pin').hasClass('conv-dirty')) $('#flow-pin').val(String(pin)).removeClass('conv-dirty');
    if (st.cal) {
        $('#flow-cal-count').text(st.cal.pulses + ' pulses counted in ' + pumpAge(st.cal.sec) + (st.cal.pulses ? '' : ' - is the water running?'));
        $('#flow-cal-idle').hide(); $('#flow-cal-running').show();
    } else {
        $('#flow-cal-running').hide(); $('#flow-cal-idle').show();
        $('#flow-cal-litres').val('');
    }
    $('#flow-cal-msg').text(st.calMsg ? 'Last calibration: ' + st.calMsg : '');
    if (fillInputs || !$('#flow-name').hasClass('conv-dirty')) {
        var fc = mainCfg('flow', true);
        $('#flow-show').prop('checked', fc.show);
        $('#flow-name').val(fc.name).removeClass('conv-dirty');
    }
}

function flowPost(data, okText) {
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: data,
        success: function() {
            $('#flow-message').html(okText);
            setTimeout(function() { loadSensors(function() { loadPumpData(function() { showFlowInfo(true); }); }); }, 1200);
        },
        error: function(x) { $('#flow-message').html('<span style="color:#c62828">' + escapeHtml(x.responseText || 'Failed') + '</span>'); }
    });
}

$(document).on('click', '#flow-info-icon, #flow-info-from-sensors', function(e) {
    e.preventDefault();
    stopPowerInfo();
    $('.display-module').removeClass('d-block').addClass('d-none');
    $('#flow-info').removeClass('d-none').addClass('d-block');
    $('#flow-message').html('');
    loadSensors(function() { loadPumpData(function() { showFlowInfo(true); }); });
});
$(document).on('click', '#flow-info-close, #flow-info-close-top', function() { refreshScreen(); });
$(document).on('change input', '#flow-q, #flow-meter', function() { $('#flow-q').addClass('conv-dirty'); });
$(document).on('change input', '#flow-name', function() { $(this).addClass('conv-dirty'); });
$(document).on('change', '#flow-meter', function() { if ($(this).val()) $('#flow-q').val(Number($(this).val()).toFixed(3)); });
$(document).on('click', '#flow-q-save', function() {
    $('#flow-q').removeClass('conv-dirty');
    flowPost({formName: 'SetFlowQ', q: $('#flow-q').val()}, 'Flow meter saved');
});
$(document).on('change', '#flow-pin', function() { $(this).addClass('conv-dirty'); });
$(document).on('click', '#flow-pin-save', function() {
    var pin = $('#flow-pin').val();
    if (pin === '32' && !confirm('GPIO32 is the RS485 TX: the RS485 sensors stop working. Gloria restarts. Continue?')) return;
    $('#flow-pin').removeClass('conv-dirty');
    flowPost({formName: 'SetFlowPin', pin: pin}, 'Saved - Gloria is restarting, reload the page in a few seconds');
});
$(document).on('click', '#flow-cal-start', function() {
    flowPost({formName: 'CalibrateGloriaFlow', action: 'start'}, 'Calibration started: let the water run into the bucket');
});
$(document).on('click', '#flow-cal-finish', function() {
    var l = $('#flow-cal-litres').val();
    if (!(Number(l) > 0)) { $('#flow-message').html('<span style="color:#c62828">Enter how many litres went into the bucket</span>'); return; }
    flowPost({formName: 'CalibrateGloriaFlow', action: 'stop', litres: l}, 'Calibrated');
});
$(document).on('click', '#flow-cal-cancel', function() {
    flowPost({formName: 'CalibrateGloriaFlow', action: 'cancel'}, 'Calibration cancelled');
});
$(document).on('change', '#flow-show', function() {
    var on = $(this).is(':checked');
    flowPost({formName: 'SetMainCard', key: 'flow', show: on ? 1 : 0}, on ? 'Shown on the main screen' : 'Taken off the main screen');
});
$(document).on('click', '#flow-name-save', function() {
    $('#flow-name').removeClass('conv-dirty');
    flowPost({formName: 'SetMainCard', key: 'flow', name: $('#flow-name').val().trim()}, 'Name saved');
});

// Volume card (2026-12-09, as Daffodil's for Pool / PipeSplit): litres through the flow meter since its Reset, kept
// on Gloria across restarts. Whole litres from 10 L up, 2 decimals below (Daffodil's flowTotalText).
function flowTotalText(l) {
    if (!(l >= 0)) return '-';
    return l >= 10 ? l.toFixed(0) : l.toFixed(2);
}
function flowSinceText(sec) {
    if (!sec) return 'since the last reset';
    var d = new Date(sec * 1000);
    return 'since ' + d.getDate() + '/' + (d.getMonth() + 1) + '/' + d.getFullYear() + ' ' + d.getHours() + ':' + String(d.getMinutes()).padStart(2, '0');
}
$(document).on('click', '#gloria-volume-reset', function() {
    if (!confirm('Reset ' + $('#gloria-volume-title').text() + ' to 0?')) return;
    var btn = $(this).prop('disabled', true);
    $.ajax({
        type: 'POST', url: '/GloriaServlet', data: {formName: 'ResetFlowTotal'},
        success: function() { setTimeout(function() { loadPumpData(function() { showPumpCard(); btn.prop('disabled', false); }); }, 1500); },
        error: function(x) { btn.prop('disabled', false); alert('Could not reset: ' + (x.responseText || 'no answer')); }
    });
});
