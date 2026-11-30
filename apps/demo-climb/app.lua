local app = {}

function app:render()
    local text = string.format("Floor: %d/100", self.floor)
    if self.over then text = "Game over - OK to restart"
    elseif self.won then text = "100 floors! OK to restart" end
    os.ui.set_text(self.status, text)
    local first = math.max(0, math.ceil(self.camera / 36))
    for i, view in ipairs(self.platform_views) do
        local floor = first + i - 1
        local screen_y = 166 - (floor * 36 - self.camera)
        if floor <= 100 and screen_y >= 30 and screen_y <= 166 then
            os.ui.set_pos(view, self.platforms[floor], math.floor(screen_y))
        else
            os.ui.set_pos(view, -1000, 0)
        end
    end
    local player_y = 154 - (self.y - self.camera)
    os.ui.set_pos(self.player, math.floor(self.x), math.floor(math.max(28, math.min(178, player_y))))
end

function app:reset()
    self.platforms = {[0] = 104}
    for i = 1, 100 do
        self.platforms[i] = math.max(8, math.min(224, self.platforms[i - 1] + math.random(-1, 1) * 24))
    end
    self.x, self.y, self.velocity, self.camera, self.floor, self.elapsed = 128, 0, 210, 0, 0, 0
    self.over, self.won = false, false
    self:render()
end

function app:step()
    local previous = self.y
    self.velocity = self.velocity - 420 * 0.01
    self.y = self.y + self.velocity * 0.01
    if self.velocity < 0 then
        for floor = math.min(100, math.floor(previous / 36)), math.max(0, math.ceil(self.y / 36)), -1 do
            local left = self.platforms[floor]
            if self.x + 10 > left and self.x < left + 80 then
                self.y, self.velocity = floor * 36, 210
                self.floor = math.max(self.floor, floor)
                if floor == 100 then self.won = true end
                break
            end
        end
    end
    self.camera = math.max(self.camera, self.y - 84)
    if self.y < self.camera - 20 then self.over = true end
end

function app:onStart()
    self.status = os.ui.label({text = "", x = 12, y = 6})
    self.platform_views = {}
    for i = 1, 5 do
        self.platform_views[i] = os.ui.label({
            text = "==========", width = 80, height = 16, monospace = true
        })
    end
    self.player = os.ui.label({text = "@", width = 14, height = 16})
    os.ui.label({text = "Auto jump - move left / right", x = 15, y = 175})
    local keys, names = {"left", "ok", "right"}, {"< Left", "Restart", "Right >"}
    for i, key in ipairs(keys) do
        os.ui.button({
            text = names[i], x = 8 + (i - 1) * 105, y = 200, width = 94, height = 34,
            onClick = function() self:onKey(key) end
        })
    end
    self:reset()
end

function app:onKey(key)
    if key == "ok" then self:reset(); return end
    if self.over or self.won then return end
    if key == "left" then self.x = math.max(0, self.x - 24)
    elseif key == "right" then self.x = math.min(300, self.x + 24) end
    self:render()
end

function app:onLoop(dt)
    if self.over or self.won then return end
    self.elapsed = self.elapsed + math.min(dt, 250)
    while self.elapsed >= 10 and not self.over and not self.won do
        self.elapsed = self.elapsed - 10
        self:step()
    end
    self:render()
end

return app
