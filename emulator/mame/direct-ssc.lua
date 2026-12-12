-- Interactive counterpart of harness.lua's SSC setup. No test timer,
-- keyboard injection or automatic exit in the interactive session.
local machine = manager.machine
local slot = assert(tonumber(os.getenv("A2_SSC_FOLLOW_BAUD")))
local tag = string.format(":sl%d:ssc:rs232:null_modem:", slot)
local function field(name)
    local port = assert(machine.ioport.ports[tag .. name], "missing " .. name)
    for _, f in pairs(port.fields) do return f end
end
local tx, rx = field("RS232_TXBAUD"), field("RS232_RXBAUD")
local by_rate = {}
for value, name in pairs(tx.settings) do by_rate[tonumber(name)] = value end
local function baud(rate)
    local setting = assert(by_rate[rate], "unsupported null modem baud")
    tx.user_value, rx.user_value = setting, setting
end
assert(os.getenv("A2_SSC_FLOW") == slot .. ":rts")
local flow = machine.ioport.ports[tag .. "FLOW_CONTROL"].fields["Flow Control"]
flow.user_value = 1
baud(9600)
local control = 0xC08B + slot * 16
local rates = { [0] = 115200, [14] = 9600, [15] = 19200 }
-- Keep the tap alive while the machine runs.
A2_FOLLOW_TAP = machine.devices[":maincpu"].spaces.program:install_write_tap(
    control, control, "direct_ssc_baud", function(_, data)
        local rate = rates[data & 15]
        if rate and tx.user_value ~= by_rate[rate] then baud(rate) end
    end)
