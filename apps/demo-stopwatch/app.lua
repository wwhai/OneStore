local app = {}

function app:render()
    os.ui.set_text(self.clock, string.format("%02d:%02d.%03d",
        math.floor(self.seconds / 60), self.seconds % 60, self.millis))
    os.ui.set_text(self.toggle, self.running and "Pause" or "Start")
end

function app:reset()
    self.seconds, self.millis, self.running = 0, 0, false
    self:render()
end

function app:onStart()
    os.ui.label({text = "Stopwatch", x = 100, y = 20})
    self.clock = os.ui.label({text = "", x = 75, y = 70})
    self.toggle = os.ui.button({
        text = "Start", x = 35, y = 115, width = 115, height = 42,
        onClick = function() self:onKey("ok") end
    })
    os.ui.button({
        text = "Reset", x = 170, y = 115, width = 115, height = 42,
        onClick = function() self:reset() end
    })
    os.ui.label({text = "OK: start/pause   Down: reset", x = 22, y = 185})
    self:reset()
end

function app:onKey(key)
    if key == "ok" then
        self.running = not self.running
        self:render()
    elseif key == "down" then
        self:reset()
    end
end

function app:onLoop(dt)
    if not self.running then return end
    local total = self.millis + dt
    self.seconds = self.seconds + math.floor(total / 1000)
    self.millis = total % 1000
    self:render()
end

return app
