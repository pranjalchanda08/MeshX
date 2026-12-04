import pytest


def pytest_addoption(parser):
    parser.addoption(
        "--port", action="store", default=None, help="Serial port for on-device UT (e.g. COM3)"
    )
    parser.addoption(
        "--baud", action="store", default="115200", help="Serial baudrate"
    )


@pytest.fixture
def serial_port(request):
    return request.config.getoption("--port")


@pytest.fixture
def baudrate(request):
    return int(request.config.getoption("--baud"))
