#include <QtTest>

#include "SampleFrame.h"
#include "StereoDelay.h"

class StereoDelayTest : public QObject
{
	Q_OBJECT

private slots:
	void sampleRateChanges()
	{
		mxm::StereoDelay delay(1, 48000);
		delay.setLength(48000);
		for (int i = 0; i < 47999; ++i)
		{
			mxm::SampleFrame frame;
			delay.tick(frame);
		}
		delay.setSampleRate(44100);
		delay.setLength(44099);
		mxm::SampleFrame impulse{1.0f, 1.0f};
		delay.tick(impulse);
		for (int i = 0; i < 44098; ++i)
		{
			mxm::SampleFrame frame;
			delay.tick(frame);
			QCOMPARE(frame[0], 0.0f);
		}
		mxm::SampleFrame output;
		delay.tick(output);
		QCOMPARE(output[0], 1.0f);
		delay.setSampleRate(96000);
		delay.setLength(95999);
		for (int i = 0; i < 100000; ++i)
		{
			mxm::SampleFrame frame;
			delay.tick(frame);
		}
	}
};

QTEST_GUILESS_MAIN(StereoDelayTest)
#include "StereoDelayTest.moc"
