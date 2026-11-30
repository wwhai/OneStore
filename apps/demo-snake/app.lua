local app = {}
local width, height = 16, 10

function app:place_food()
    local occupied = {}
    for _, cell in ipairs(self.snake) do occupied[(cell.y - 1) * width + cell.x] = true end
    local free = width * height - #self.snake
    if free == 0 then
        self.won = true
        self.food = nil
        return
    end
    local choice = math.random(free)
    for y = 1, height do
        for x = 1, width do
            if not occupied[(y - 1) * width + x] then
                choice = choice - 1
                if choice == 0 then
                    self.food = {x = x, y = y}
                    return
                end
            end
        end
    end
end

function app:render()
    local text = "Score: " .. self.score
    if self.over then text = "Game over - OK to restart"
    elseif self.won then text = "You win - OK to restart" end
    os.ui.set_text(self.status, text)
    local grid = {}
    for y = 1, height do
        grid[y] = {}
        for x = 1, width do grid[y][x] = " ." end
    end
    if self.food then grid[self.food.y][self.food.x] = " *" end
    for i, cell in ipairs(self.snake) do grid[cell.y][cell.x] = i == 1 and " @" or " o" end
    for y = 1, height do
        os.ui.set_text(self.rows[y], table.concat(grid[y]))
    end
end

function app:reset()
    self.snake = {{x = 8, y = 5}, {x = 7, y = 5}, {x = 6, y = 5}}
    self.dx, self.dy, self.elapsed, self.score = 1, 0, 0, 0
    self.over, self.won, self.turned = false, false, false
    self:place_food()
    self:render()
end

function app:step()
    local head = {x = self.snake[1].x + self.dx, y = self.snake[1].y + self.dy}
    local grows = head.x == self.food.x and head.y == self.food.y
    self.turned = false
    if head.x < 1 or head.x > width or head.y < 1 or head.y > height then
        self.over = true
    else
        -- The tail vacates its cell on a non-growing move.
        for i = 1, #self.snake - (grows and 0 or 1) do
            if self.snake[i].x == head.x and self.snake[i].y == head.y then self.over = true end
        end
    end
    if not self.over then
        table.insert(self.snake, 1, head)
        if grows then
            self.score = self.score + 1
            self:place_food()
        else
            table.remove(self.snake)
        end
    end
    self:render()
end

function app:onStart()
    self.rows = {}
    self.status = os.ui.label({text = "", x = 12, y = 6})
    for y = 1, height do
        self.rows[y] = os.ui.label({
            text = "", x = 28, y = 28 + (y - 1) * 16, width = 264, height = 16,
            monospace = true
        })
    end
    local keys = {"left", "up", "down", "right", "ok"}
    local names = {"<", "^", "v", ">", "Reset"}
    for i, key in ipairs(keys) do
        os.ui.button({
            text = names[i], x = 8 + (i - 1) * 62, y = 195, width = 56, height = 36,
            onClick = function() self:onKey(key) end
        })
    end
    self:reset()
end

function app:onKey(key)
    if key == "ok" then self:reset(); return end
    if self.over or self.won or self.turned then return end
    local directions = {left = {-1, 0}, right = {1, 0}, up = {0, -1}, down = {0, 1}}
    local direction = directions[key]
    if direction and not (direction[1] == -self.dx and direction[2] == -self.dy) then
        self.dx, self.dy = direction[1], direction[2]
        self.turned = true
    end
end

function app:onLoop(dt)
    if self.over or self.won then return end
    self.elapsed = self.elapsed + math.min(dt, 250)
    while self.elapsed >= 150 and not self.over and not self.won do
        self.elapsed = self.elapsed - 150
        self:step()
    end
end

return app
