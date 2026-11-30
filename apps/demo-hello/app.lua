local app = {}

function app:onStart(ctx)
    self.count = tonumber((os.fs.read("count.txt"))) or 0
    self.title = os.ui.label({text = "Hello, OneStore!", x = 35, y = 30})
    self.counter = os.ui.label({text = "Count: " .. self.count, x = 35, y = 65})
    self.button = os.ui.button({
        text = "Tap me",
        x = 35, y = 105, width = 130, height = 45,
        onClick = function()
            self.count = self.count + 1
            os.ui.set_text(self.counter, "Count: " .. self.count)
            local ok, err = os.fs.write("count.txt", tostring(self.count))
            if not ok then os.log.print("Save failed: " .. err) end
        end
    })
    os.log.print("Started " .. ctx.id)
end

function app:onStop()
    os.log.print("Stopped demo-hello")
end

return app
