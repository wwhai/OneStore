local app = {}

function app:onStart()
    os.ui.label({text = "ADC Voltage", x = 95, y = 25})
    self.output = os.ui.label({text = "Waiting for first sample...", x = 20, y = 75, width = 280})
    os.ui.label({
        text = "Sample interval: 5 seconds\nInput is selected by the host.\nSIM means synthetic PC data.",
        x = 20, y = 135, width = 280
    })
    self.timer = os.timer.start(5000, function()
        local mv, simulated = os.adc.read()
        local text
        if mv == nil then
            text = "ADC error: " .. simulated
        else
            text = string.format("%s %d.%03d V", simulated and "[SIM]" or "[ADC]",
                math.floor(mv / 1000), mv % 1000)
        end
        os.ui.set_text(self.output, text)
        os.log.print(text)
    end, true)
end

function app:onStop()
    if self.timer then
        os.timer.cancel(self.timer)
        self.timer = nil
    end
end

return app
