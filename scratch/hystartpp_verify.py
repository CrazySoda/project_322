import matplotlib.pyplot as plt
import re

# Parse data
time = []
cwnd = []
css_events = []

with open('scratch/hystartpp.dat', 'r') as f:
    for line in f:
        # Match trace line: <time> <cwnd>
        # e.g. "0.10123 14480"
        # Avoid lines starting with non-digit (log messages)
        parts = line.split()
        if len(parts) == 2 and re.match(r'^\d+\.\d+$', parts[0]):
            try:
                t = float(parts[0])
                c = int(parts[1])
                time.append(t)
                cwnd.append(c)
            except ValueError:
                pass
        
        # Capture CSS events for annotation
        if "Entering CSS" in line:
            # We don't have exact time in log message unless we parse it, but usually logs are sequential.
            # We can approximate from last known time.
            if time:
                css_events.append((time[-1], "Enter CSS"))
        elif "Entering Congestion Avoidance" in line:
            if time:
                css_events.append((time[-1], "Enter CA"))

# Plot
plt.figure(figsize=(10, 6))
plt.plot(time, cwnd, label='Cwnd')
plt.xlabel('Time (s)')
plt.ylabel('Congestion Window (Bytes)')
plt.title('Hystart++ Cwnd Growth')
plt.grid(True)

# Annotate events
for t, label in css_events:
    plt.axvline(x=t, color='r', linestyle='--', alpha=0.5)
    plt.text(t, max(cwnd)*0.8, label, rotation=90, verticalalignment='center')

plt.legend()
plt.savefig('scratch/hystart_cwnd.png')
print("Plot saved to scratch/hystart_cwnd.png")
