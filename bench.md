## Engine measurements

- Crossover sum: flat within 1.13 dB from 40 Hz to 4 kHz
- Drone on low E: 0.230 cents, 51.7 dB pure
- Envelope filter: hard notes open to 0.93, softer ones to 0.72

### Sound bench

| Measure | Result | Mark |
|---|---|---|
| Noise floor, song default | -240.0 dBFS | under -120 |
| Noise floor, everything on | -150.6 dBFS | under -120 |
| Aliasing, Clean path (reference) | -122.3 dB | under -110 |
| Aliasing, Drive, model, 2.1 kHz hard | -79.1 dB | under -78 |
| Aliasing, Drive, model, 330 Hz hard | -77.1 dB | under -76 |
| Aliasing, Valve preamp, 2.1 kHz hard | -77.4 dB | under -74 |
| Aliasing, Valve preamp, 330 Hz hard | -72.9 dB | under -70 |
| Aliasing, Drive into preamp, 1.1 kHz | -74.0 dB | under -69 |
| Aliasing, Preamp flipped to Cut, 2.1 kHz | -73.2 dB | under -70 |
| Aliasing, Output iron at full, 110 Hz | -83.0 dB | under -80 |
| Aliasing, Limiter working hard, 2.1 kHz | -77.5 dB | under -74 |
| Aliasing, Gloss pad saw, 220 Hz, bright | -67.0 dB | under -64 |
| Aliasing, Gloss pad square, 330 Hz, bright | -65.7 dB | under -64 |
| Level jump, Drive on | +0.5 dB | within 1.5 |
| Level jump, Valve preamp on | +1.3 dB | within 2.0 |
| Level jump, Dimension on | +0.0 dB | within 1.0 |
| Level jump, Low compressor on | +1.5 dB | within 2.0 |
| Level jump, Envelope filter on | -0.8 dB | within 2.0 |
| Level jump, Wah on | -0.1 dB | within 2.5 |
| Level jump, Grains on | +0.2 dB | within 1.0 |
| Level jump, Delay on | +0.0 dB | within 1.0 |
| Level jump, Reverb on | +0.0 dB | within 1.0 |
| Clicks, worst switch (Preamp on) | 1.29x steady | 1.6x or 3 |
| Tail block cost against playing | 0.87x | under 1.5x |

| Case | 64 samples | 128 samples |
|---|---|---|
| Song default, modelled drive | 5.2% | 4.5% |
| Everything on, Bloom at 80% | 12.4% | 12.4% |
| Everything on, light effects | 11.4% | 11.6% |
| Everything on, tape delay and Haze grains | 14.5% | 11.9% |
| Everything on, Cloud reverb | 14.4% | 13.6% |
| Everything on, Impulse reverb (2 s) | 13.3% | 11.3% |
| Everything on, Galaxy delay and Arp grains | 16.5% | 15.6% |
| Groove: wah, auto filter and Dimension | 5.7% | 5.7% |
| Kuddle, Voodoo (Keystone asleep) | 2.0% | 2.3% |
| Kuddle with the room on | 2.5% | 1.9% |

CPU is the share of one core for one Keystone at 48 kHz, measured on the build machine.
