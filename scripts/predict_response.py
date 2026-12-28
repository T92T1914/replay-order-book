"""Predicts the response time of every message from its service time and its schedule.

The book thread serves messages one at a time and in order, so it is a queue with one
server. Lindley's recursion gives the response time of such a queue exactly. A message
starts when it has arrived and the one before it is done:

    done[i] = max(arrival[i], done[i - 1]) + service[i]
    response[i] = done[i] - arrival[i]

The arrivals are the intended times and the service times are the measured ones, updated
minus dequeued. Nothing is fitted. The model leaves out everything else that takes time:
parsing, the handoff between the processors, and what the book thread does between two
messages. A delay in one of them also holds back every message that waits behind it, so
the gap between the measured and the predicted time can be far larger than the delay.

The service times come from the same run as the measured response times. The prediction
is therefore no forecast. It says how much of the measured time follows from the service
times and the schedule alone. Apart from the clock offset and the rounding of the stamps
it cannot lie above the measurement.
"""


def waits_for_the_book(arrivals, taken, done):
    """How long each message was due, with the one before it done, until the book thread took it.

    This is the time the prediction leaves out. The recursion over the sum of the wait and
    the service time of each message gives the measured response times back exactly.
    """
    free = [arrivals[0], *done[:-1]] if len(done) else []
    return [t - max(arrival, before) for arrival, before, t in zip(arrivals, free, taken)]


def predict_response(arrivals, services):
    """Returns the predicted response time of each message, in the unit of the inputs."""
    if len(arrivals) != len(services):
        raise ValueError("each message needs one arrival and one service time")
    predicted = []
    done = None
    for arrival, service in zip(arrivals, services):
        done = (arrival if done is None or arrival > done else done) + service
        predicted.append(done - arrival)
    return predicted
